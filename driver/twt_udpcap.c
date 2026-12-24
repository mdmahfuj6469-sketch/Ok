// SPDX-License-Identifier: GPL-2.0
/*
 * UDP packet capture.
 *
 * KPROBES are disabled in the target kernel (CONFIG_KPROBES=n), so capture is
 * implemented with netfilter hooks (LOCAL_OUT / LOCAL_IN) instead of kprobes.
 * Packets are stored in a lock-protected ring buffer and drained by the
 * UDP_CAP_READ / UDP_CAP_READ_V2 ioctls.
 */
#include "twt_internal.h"
#include <linux/netfilter.h>
#include <linux/netfilter_ipv4.h>
#include <linux/ip.h>
#include <linux/udp.h>
#include <linux/skbuff.h>
#include <linux/in.h>
#include <linux/net.h>
#include <net/net_namespace.h>
#include <net/sock.h>

#define TWT_UDP_RING_SIZE 256

static struct {
	struct mutex lock;
	struct nf_hook_ops ops_out;
	struct nf_hook_ops ops_in;
	bool hooks_registered;

	bool active;
	int target_pid;
	kuid_t target_uid;
	bool uid_valid;
	u16 min_payload;
	u16 max_payload;

	struct sock *bound_sk;
	u64 generation;
	u64 cutover_ns;

	struct twt_udp_cap_packet *ring;
	u32 ring_size;
	u64 head;
	u64 tail;
	u64 captured;
	u64 overflow;
	u64 seq;
	spinlock_t ring_lock;
} twt_udp = {
	.lock = __MUTEX_INITIALIZER(twt_udp.lock),
	.ring_lock = __SPIN_LOCK_UNLOCKED(twt_udp.ring_lock),
};

static u32 twt_sock_uid(struct sock *sk)
{
	struct socket *sock;
	struct inode *inode;

	if (!sk)
		return 0xFFFFFFFFu;
	sock = sk->sk_socket;
	if (!sock || !sock->file)
		return 0xFFFFFFFFu;
	inode = sock->file->f_inode;
	if (!inode)
		return 0xFFFFFFFFu;
	return (u32)from_kuid(&init_user_ns, inode->i_uid);
}

static void twt_udp_emit(struct sk_buff *skb, struct sock *sk)
{
	struct iphdr iph;
	struct udphdr uh;
	struct twt_udp_cap_packet *pkt;
	unsigned long flags;
	int noff, ihl;
	u16 plen, paylen, maxp;
	u32 uid;

	if (!READ_ONCE(twt_udp.active) || !twt_udp.ring)
		return;

	noff = skb_network_offset(skb);
	if (noff < 0)
		return;
	if (skb_copy_bits(skb, noff, &iph, sizeof(iph)))
		return;
	if (iph.version != 4 || iph.protocol != IPPROTO_UDP)
		return;
	ihl = iph.ihl * 4;
	if (ihl < 20)
		return;
	if (skb_copy_bits(skb, noff + ihl, &uh, sizeof(uh)))
		return;

	plen = ntohs(uh.len);
	if (plen <= sizeof(uh))
		return;
	paylen = plen - sizeof(uh);
	if (paylen < READ_ONCE(twt_udp.min_payload))
		return;

	maxp = READ_ONCE(twt_udp.max_payload);
	if (!maxp)
		maxp = TWT_UDP_CAP_MAX_PAYLOAD;
	if (maxp > TWT_UDP_CAP_MAX_PAYLOAD)
		maxp = TWT_UDP_CAP_MAX_PAYLOAD;

	uid = twt_sock_uid(sk);

	spin_lock_irqsave(&twt_udp.ring_lock, flags);
	if (twt_udp.head - twt_udp.tail >= twt_udp.ring_size) {
		twt_udp.overflow++;
		spin_unlock_irqrestore(&twt_udp.ring_lock, flags);
		return;
	}

	pkt = &twt_udp.ring[twt_udp.head % twt_udp.ring_size];
	memset(pkt, 0, sizeof(*pkt));
	pkt->seq = ++twt_udp.seq;
	pkt->ts_ns = ktime_get_ns();
	pkt->src_ip = iph.saddr;
	pkt->dst_ip = iph.daddr;
	pkt->src_port = uh.source;
	pkt->dst_port = uh.dest;
	pkt->sock_uid = uid;
	if (paylen > maxp) {
		pkt->flags |= TWT_UDP_CAP_F_TRUNC;
		pkt->payload_len = maxp;
	} else {
		pkt->payload_len = paylen;
	}
	if (pkt->payload_len) {
		unsigned int want = pkt->payload_len;

		if (skb_copy_bits(skb, noff + ihl + sizeof(uh), pkt->payload,
				  want))
			pkt->payload_len = 0;
	}
	twt_udp.head++;
	twt_udp.captured++;
	spin_unlock_irqrestore(&twt_udp.ring_lock, flags);
}

static unsigned int twt_nf_hook(void *priv, struct sk_buff *skb,
				const struct nf_hook_state *state)
{
	struct sock *sk = skb->sk;
	int hooknum = state ? state->hook : -1;

	if (!READ_ONCE(twt_udp.active))
		return NF_ACCEPT;

	if (state && state->pf != NFPROTO_IPV4)
		return NF_ACCEPT;

	if (hooknum == NF_INET_LOCAL_OUT) {
		if (twt_udp.bound_sk) {
			if (sk != twt_udp.bound_sk)
				return NF_ACCEPT;
		} else if (twt_udp.uid_valid) {
			if (!sk || twt_sock_uid(sk) !=
			    (u32)from_kuid(&init_user_ns, twt_udp.target_uid))
				return NF_ACCEPT;
		} else {
			return NF_ACCEPT;
		}
	} else if (hooknum == NF_INET_LOCAL_IN) {
		if (twt_udp.bound_sk) {
			struct iphdr iph;
			struct udphdr uh;
			int noff = skb_network_offset(skb);

			if (noff < 0)
				return NF_ACCEPT;
			if (skb_copy_bits(skb, noff, &iph, sizeof(iph)))
				return NF_ACCEPT;
			if (iph.ihl * 4 < 20)
				return NF_ACCEPT;
			if (skb_copy_bits(skb, noff + iph.ihl * 4, &uh,
					  sizeof(uh)))
				return NF_ACCEPT;
			if (ntohs(uh.dest) !=
			    ntohs(inet_sk(twt_udp.bound_sk)->inet_sport))
				return NF_ACCEPT;
		}
		/* without a bound socket the skb carries no owner info at
		 * LOCAL_IN; capture all IPv4 UDP traffic */
	} else {
		return NF_ACCEPT;
	}

	twt_udp_emit(skb, sk);
	return NF_ACCEPT;
}

static void twt_udp_reset_ring(void)
{
	unsigned long flags;

	spin_lock_irqsave(&twt_udp.ring_lock, flags);
	twt_udp.head = 0;
	twt_udp.tail = 0;
	twt_udp.captured = 0;
	twt_udp.overflow = 0;
	twt_udp.seq = 0;
	spin_unlock_irqrestore(&twt_udp.ring_lock, flags);
}

static long twt_udp_enable(unsigned long arg)
{
	struct twt_udp_cap_init_req req;
	struct task_struct *task;
	kuid_t uid;
	int ret = 0;

	if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
		return -EFAULT;
	if (req.pid <= 0)
		return -EINVAL;

	task = twt_find_task_by_pid(req.pid);
	if (!task)
		return -ESRCH;
	rcu_read_lock();
	uid = __task_cred(task)->uid;
	rcu_read_unlock();
	put_task_struct(task);

	mutex_lock(&twt_udp.lock);

	if (!twt_udp.ring) {
		twt_udp.ring = vmalloc(sizeof(struct twt_udp_cap_packet) *
				       TWT_UDP_RING_SIZE);
		if (!twt_udp.ring) {
			mutex_unlock(&twt_udp.lock);
			return -ENOMEM;
		}
		twt_udp.ring_size = TWT_UDP_RING_SIZE;
	}
	twt_udp_reset_ring();

	twt_udp.target_pid = req.pid;
	twt_udp.target_uid = uid;
	twt_udp.uid_valid = true;
	twt_udp.min_payload = req.min_payload;
	twt_udp.max_payload = req.max_payload ?
			      min_t(u16, req.max_payload,
				    TWT_UDP_CAP_MAX_PAYLOAD) :
			      TWT_UDP_CAP_MAX_PAYLOAD;
	if (twt_udp.bound_sk) {
		sock_put(twt_udp.bound_sk);
		twt_udp.bound_sk = NULL;
	}
	WRITE_ONCE(twt_udp.active, true);

	if (!twt_udp.hooks_registered) {
		memset(&twt_udp.ops_out, 0, sizeof(twt_udp.ops_out));
		twt_udp.ops_out.hook = twt_nf_hook;
		twt_udp.ops_out.pf = NFPROTO_IPV4;
		twt_udp.ops_out.hooknum = NF_INET_LOCAL_OUT;
		twt_udp.ops_out.priority = 0;

		memset(&twt_udp.ops_in, 0, sizeof(twt_udp.ops_in));
		twt_udp.ops_in.hook = twt_nf_hook;
		twt_udp.ops_in.pf = NFPROTO_IPV4;
		twt_udp.ops_in.hooknum = NF_INET_LOCAL_IN;
		twt_udp.ops_in.priority = 0;

		ret = nf_register_net_hook(&init_net, &twt_udp.ops_out);
		if (ret) {
			WRITE_ONCE(twt_udp.active, false);
			mutex_unlock(&twt_udp.lock);
			return ret;
		}
		ret = nf_register_net_hook(&init_net, &twt_udp.ops_in);
		if (ret) {
			nf_unregister_net_hook(&init_net, &twt_udp.ops_out);
			WRITE_ONCE(twt_udp.active, false);
			mutex_unlock(&twt_udp.lock);
			return ret;
		}
		twt_udp.hooks_registered = true;
	}

	mutex_unlock(&twt_udp.lock);
	return 0;
}

static void twt_udp_do_stop(void)
{
	mutex_lock(&twt_udp.lock);
	WRITE_ONCE(twt_udp.active, false);
	if (twt_udp.hooks_registered) {
		nf_unregister_net_hook(&init_net, &twt_udp.ops_out);
		nf_unregister_net_hook(&init_net, &twt_udp.ops_in);
		twt_udp.hooks_registered = false;
	}
	if (twt_udp.bound_sk) {
		sock_put(twt_udp.bound_sk);
		twt_udp.bound_sk = NULL;
	}
	twt_udp.uid_valid = false;
	twt_udp_reset_ring();
	mutex_unlock(&twt_udp.lock);
}

static u32 twt_udp_drain(struct twt_udp_cap_packet *out, u32 max)
{
	unsigned long flags;
	u32 n = 0;

	spin_lock_irqsave(&twt_udp.ring_lock, flags);
	while (n < max && twt_udp.tail != twt_udp.head) {
		if (twt_udp.ring)
			memcpy(&out[n], &twt_udp.ring[twt_udp.tail %
				       twt_udp.ring_size], sizeof(*out));
		twt_udp.tail++;
		n++;
	}
	spin_unlock_irqrestore(&twt_udp.ring_lock, flags);
	return n;
}

static long twt_udp_read(unsigned long arg, bool v2)
{
	struct twt_udp_cap_read_v2_req req;
	struct twt_udp_cap_packet *buf;
	u32 count;
	u64 overflow, captured, gen, cutover;
	u32 flags;
	long ret = 0;

	memset(&req, 0, sizeof(req));
	if (v2) {
		if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
			return -EFAULT;
		if (req.version != TWT_UDP_CAP_READ_ABI_VERSION)
			return -EINVAL;
	} else {
		struct twt_udp_cap_read_req r1;

		if (copy_from_user(&r1, (void __user *)arg, sizeof(r1)))
			return -EFAULT;
		req.buf = r1.buf;
		req.max_count = r1.max_count;
	}

	if (req.max_count == 0 || req.max_count > TWT_UDP_CAP_READ_MAX)
		return -EINVAL;

	buf = vmalloc(sizeof(*buf) * req.max_count);
	if (!buf)
		return -ENOMEM;

	count = twt_udp_drain(buf, req.max_count);
	if (count && copy_to_user((void __user *)(uintptr_t)req.buf, buf,
				  sizeof(*buf) * count))
		ret = -EFAULT;

	mutex_lock(&twt_udp.lock);
	overflow = twt_udp.overflow;
	captured = twt_udp.captured;
	gen = twt_udp.generation;
	cutover = twt_udp.cutover_ns;
	flags = 0;
	if (twt_udp.active)
		flags |= TWT_UDP_CAP_STATE_RUNNING;
	if (twt_udp.bound_sk)
		flags |= TWT_UDP_CAP_STATE_EXACT_BOUND;
	mutex_unlock(&twt_udp.lock);

	vfree(buf);
	if (ret)
		return ret;

	if (v2) {
		req.out_count = count;
		req.overflow = overflow;
		req.captured = captured;
		req.generation = gen;
		req.cutover_ns = cutover;
		req.out_flags = flags;
		if (copy_to_user((void __user *)arg, &req, sizeof(req)))
			return -EFAULT;
	} else {
		struct twt_udp_cap_read_req r1;

		memset(&r1, 0, sizeof(r1));
		r1.buf = req.buf;
		r1.max_count = req.max_count;
		r1.out_count = count;
		r1.overflow = overflow;
		r1.captured = captured;
		if (copy_to_user((void __user *)arg, &r1, sizeof(r1)))
			return -EFAULT;
	}
	return 0;
}

static long twt_udp_bind_fd(unsigned long arg)
{
	struct twt_udp_cap_bind_req req;
	struct task_struct *task;
	struct files_struct *files;
	struct file *file = NULL;
	struct sock *sk = NULL;
	struct socket *sock;

	if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
		return -EFAULT;
	if (req.version != TWT_UDP_CAP_BIND_ABI_VERSION)
		return -EINVAL;
	if (req.pid <= 0 || req.target_fd < 0)
		return -EINVAL;

	task = twt_find_task_by_pid(req.pid);
	if (!task)
		return -ESRCH;

	rcu_read_lock();
	files = rcu_dereference(task->files);
	if (files && atomic_inc_not_zero(&files->count)) {
		struct fdtable *fdt = files_fdtable(files);

		if ((unsigned int)req.target_fd < fdt->max_fds) {
			file = rcu_dereference_raw(fdt->fd[req.target_fd]);
			if (file)
				get_file(file);
		}
		atomic_dec(&files->count);
	}
	rcu_read_unlock();
	put_task_struct(task);
	if (!file)
		return -EBADF;

	sock = file->private_data;
	if (sock && sock->sk && sock->sk->sk_protocol == IPPROTO_UDP) {
		sk = sock->sk;
		sock_hold(sk);
	}
	fput(file);
	if (!sk)
		return -EINVAL;

	mutex_lock(&twt_udp.lock);
	if (twt_udp.bound_sk)
		sock_put(twt_udp.bound_sk);
	twt_udp.bound_sk = sk;
	twt_udp.generation++;
	req.out_generation = twt_udp.generation;
	req.out_cutover_ns = ktime_get_ns();
	twt_udp.cutover_ns = req.out_cutover_ns;
	mutex_unlock(&twt_udp.lock);

	if (copy_to_user((void __user *)arg, &req, sizeof(req)))
		return -EFAULT;
	return 0;
}

long twt_udp_ioctl(unsigned int nr, unsigned long arg)
{
	switch (nr) {
	case TWT_NR_UDP_CAP_ENABLE:
		return twt_udp_enable(arg);
	case TWT_NR_UDP_CAP_READ:
		return twt_udp_read(arg, false);
	case TWT_NR_UDP_CAP_READ_V2:
		return twt_udp_read(arg, true);
	case TWT_NR_UDP_CAP_STOP:
		twt_udp_do_stop();
		return 0;
	case TWT_NR_UDP_CAP_BIND_FD:
		return twt_udp_bind_fd(arg);
	default:
		return -ENOTTY;
	}
}

void twt_udp_module_exit(void)
{
	twt_udp_do_stop();
	if (twt_udp.ring) {
		vfree(twt_udp.ring);
		twt_udp.ring = NULL;
	}
}
