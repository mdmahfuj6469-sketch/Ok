// SPDX-License-Identifier: GPL-2.0
/*
 * paradise_main.c - character device + ioctl dispatch + stealth.
 *
 * Target : Linux 4.14 arm64 (non-GKI), kernel 4.14.186-esp on mt6833.
 * Style  : no inline hooks, no syscall patching, no kallsyms lookups.
 *
 * Behaviour
 * ---------
 *  - One character device is created with a random 6 character [a-z0-9]
 *    name, mode 0600, root:root. No stock name such as /dev/samlog.
 *  - Every request is served through the ioctl ABI in paradise_abi.h, which
 *    mirrors the userspace paradise_api.h one to one.
 *  - The module is completely silent: zero printk() calls, so dmesg stays
 *    clean and no load banner ends up in the kernel ring buffer.
 *  - ~300 ms after init it unlinks itself from the module list and drops its
 *    module kobject. /proc/modules, /sys/module and /proc/kallsyms all stop
 *    reporting it.
 *  - HWBP commands are accepted and treated as no-ops (return 0), the other
 *    experimental families answer -EOPNOTSUPP.
 */
#include <linux/init.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/types.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/random.h>
#include <linux/workqueue.h>
#include <linux/kobject.h>
#include <linux/list.h>
#include <linux/string.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/version.h>
#include <linux/stddef.h>
#ifdef CONFIG_COMPAT
#include <linux/compat.h>
#endif

#include "paradise_drv.h"

#define PDR_NODE_LEN		6
#define PDR_HIDE_DELAY_MS	300

static dev_t		pdr_devt;
static struct cdev	pdr_cdev;
static struct class	*pdr_class;
static char		pdr_node[PDR_NODE_LEN + 1];
static struct delayed_work pdr_hide_work;
static bool		pdr_hidden;

/* ------------------------------------------------------------------ */
/* state reported to userspace                                         */
/* ------------------------------------------------------------------ */
u32 pdr_features(void)
{
	return PARADISE_FEAT_READ | PARADISE_FEAT_WRITE |
	       PARADISE_FEAT_BATCH_READ | PARADISE_FEAT_PROC |
	       PARADISE_FEAT_MODULE_BASE | PARADISE_FEAT_TOUCH |
	       PARADISE_FEAT_HWBP_NOOP | PARADISE_FEAT_IPI_REGS |
	       PARADISE_FEAT_IPI_FP | PARADISE_FEAT_IPI_WRITE |
	       PARADISE_FEAT_IPI_SAMPLE | PARADISE_FEAT_TLS;
}

void pdr_node_name(char *buf, unsigned int len)
{
	if (!buf || !len)
		return;
	strncpy(buf, pdr_node, len - 1);
	buf[len - 1] = '\0';
}

/* ------------------------------------------------------------------ */
/* stealth                                                             */
/* ------------------------------------------------------------------ */
static void pdr_gen_name(void)
{
	static const char charset[] = "abcdefghijklmnopqrstuvwxyz0123456789";
	u8 rnd[PDR_NODE_LEN];
	int i;

	get_random_bytes(rnd, sizeof(rnd));
	for (i = 0; i < PDR_NODE_LEN; i++)
		pdr_node[i] = charset[rnd[i] % (sizeof(charset) - 1)];
	pdr_node[PDR_NODE_LEN] = '\0';
}

/*
 * Unlinking from the module list removes the module from /proc/modules and,
 * because kallsyms walks the very same list, from /proc/kallsyms too.
 * Dropping the module kobject takes /sys/module/<name> out of sysfs.
 */
static void pdr_hide(struct work_struct *work)
{
	if (pdr_hidden)
		return;
	pdr_hidden = true;

	list_del(&THIS_MODULE->list);
	kobject_del(&THIS_MODULE->mkobj.kobj);
}

/* ------------------------------------------------------------------ */
/* ioctl                                                               */
/* ------------------------------------------------------------------ */
static int pdr_hello(struct pdr_hello *req)
{
	if (req->magic != PARADISE_ABI_MAGIC)
		return -EINVAL;

	req->magic = PARADISE_ABI_MAGIC;
	req->version = PARADISE_ABI_VERSION;
	req->features = pdr_features();
	req->node_len = (pdr_u32)strlen(pdr_node);
	memset(req->node, 0, sizeof(req->node));
	memcpy(req->node, pdr_node,
	       min_t(size_t, strlen(pdr_node), sizeof(req->node)));
	return 0;
}

static long pdr_do_ioctl(unsigned int cmd, unsigned long arg)
{
	void __user *uarg = (void __user *)arg;
	int ret = 0;

#define PDR_COPY_IN(type, var)						\
	do {								\
		if (copy_from_user(&(var), uarg, sizeof(var)))		\
			return -EFAULT;					\
	} while (0)

#define PDR_COPY_OUT(type, var)						\
	do {								\
		if (copy_to_user(uarg, &(var), sizeof(var)))		\
			return -EFAULT;					\
	} while (0)

	switch (cmd) {
	case PARADISE_IOC_HELLO: {
		struct pdr_hello req;

		PDR_COPY_IN(struct pdr_hello, req);
		ret = pdr_hello(&req);
		if (!ret) {
			const struct pdr_hello *out = &req;
			PDR_COPY_OUT(struct pdr_hello, *out);
		}
		return ret;
	}

	case PARADISE_IOC_READ: {
		struct pdr_rw req;

		PDR_COPY_IN(struct pdr_rw, req);
		if (!req.size)
			return -EINVAL;
		return pdr_read(req.pid, req.addr, req.buf, req.size);
	}

	case PARADISE_IOC_WRITE: {
		struct pdr_rw req;

		PDR_COPY_IN(struct pdr_rw, req);
		if (!req.size)
			return -EINVAL;
		return pdr_write(req.pid, req.addr, req.buf, req.size);
	}

	case PARADISE_IOC_READ_BATCH: {
		struct pdr_batch_read req;

		PDR_COPY_IN(struct pdr_batch_read, req);
		return pdr_read_batch(&req);
	}

	case PARADISE_IOC_GET_PID: {
		struct pdr_pid_req req;
		s32 pid = 0;

		PDR_COPY_IN(struct pdr_pid_req, req);
		ret = pdr_find_pid(req.name, &pid);
		if (ret)
			return ret;
		req.pid = pid;
		PDR_COPY_OUT(struct pdr_pid_req, req);
		return 0;
	}

	case PARADISE_IOC_IS_ALIVE: {
		struct pdr_alive_req req;
		s32 alive = 0;

		PDR_COPY_IN(struct pdr_alive_req, req);
		ret = pdr_is_alive(req.pid, &alive);
		if (ret)
			return ret;
		req.alive = alive;
		PDR_COPY_OUT(struct pdr_alive_req, req);
		return 0;
	}

	case PARADISE_IOC_LIST_PROCS: {
		struct pdr_list_req req;

		PDR_COPY_IN(struct pdr_list_req, req);
		return pdr_list_procs(req.bitmap, req.bitmap_size,
				      req.count_out);
	}

	case PARADISE_IOC_MODULE_BASE: {
		struct pdr_mod_base req;
		u64 base = 0;

		PDR_COPY_IN(struct pdr_mod_base, req);
		ret = pdr_module_base(req.pid, req.name, &base);
		if (ret)
			return ret;
		req.base = base;
		PDR_COPY_OUT(struct pdr_mod_base, req);
		return 0;
	}

	case PARADISE_IOC_GET_TLS: {
		struct pdr_tls_req req;
		u64 value = 0;

		PDR_COPY_IN(struct pdr_tls_req, req);
		ret = pdr_get_tls(req.tid, req.main_of, &value);
		if (ret)
			return ret;
		req.value = value;
		PDR_COPY_OUT(struct pdr_tls_req, req);
		return 0;
	}

	case PARADISE_IOC_TOUCH_INIT: {
		struct pdr_touch_init req;

		PDR_COPY_IN(struct pdr_touch_init, req);
		return pdr_touch_init(req.abs_x, req.abs_y, req.backend);
	}

	case PARADISE_IOC_TOUCH_POINT: {
		struct pdr_touch_pt req;

		PDR_COPY_IN(struct pdr_touch_pt, req);
		return pdr_touch_point(req.op, req.slot, req.x, req.y);
	}

	case PARADISE_IOC_TOUCH_RAW: {
		struct pdr_touch_evt req;

		PDR_COPY_IN(struct pdr_touch_evt, req);
		return pdr_touch_raw(req.command, req.x, req.y, req.mask);
	}

	/* hardware breakpoints: accepted, deliberately a no-op */
	case PARADISE_IOC_HWBP_SET: {
		struct pdr_bp_set req;

		PDR_COPY_IN(struct pdr_bp_set, req);
		return pdr_bp_set(0, &req);
	}
	case PARADISE_IOC_HWBP_REMOVE:
	case PARADISE_IOC_HWBP_CLEAR_RECORDS: {
		struct pdr_bp_clear req;

		PDR_COPY_IN(struct pdr_bp_clear, req);
		return pdr_bp_remove(0, &req);
	}
	case PARADISE_IOC_HWBP_GET_CONFIG: {
		struct pdr_bp_get_config req;

		PDR_COPY_IN(struct pdr_bp_get_config, req);
		return pdr_bp_get_config(0, &req);
	}
	case PARADISE_IOC_HWBP_GET_RECORDS: {
		struct pdr_bp_records req;

		PDR_COPY_IN(struct pdr_bp_records, req);
		return pdr_bp_get_records(0, &req);
	}
	case PARADISE_IOC_HWBP_SET_RECORD: {
		struct pdr_bp_set_record req;

		PDR_COPY_IN(struct pdr_bp_set_record, req);
		return pdr_bp_set_record(0, &req);
	}

	/* instrumentation registers */
	case PARADISE_IOC_IPI_READ_REGS: {
		struct pdr_ipi_read req;

		PDR_COPY_IN(struct pdr_ipi_read, req);
		return pdr_ipi_read_regs(req.tid, req.out);
	}
	case PARADISE_IOC_IPI_READ_FP: {
		struct pdr_ipi_read req;

		PDR_COPY_IN(struct pdr_ipi_read, req);
		return pdr_ipi_read_fp(req.tid, req.out);
	}
	case PARADISE_IOC_IPI_WRITE_REG: {
		struct pdr_ipi_write_reg req;

		PDR_COPY_IN(struct pdr_ipi_write_reg, req);
		return pdr_ipi_write_reg(req.tid, req.reg_idx, req.value);
	}
	case PARADISE_IOC_IPI_WRITE_QREG: {
		struct pdr_ipi_write_qreg req;

		PDR_COPY_IN(struct pdr_ipi_write_qreg, req);
		return pdr_ipi_write_qreg(req.tid, req.reg_idx, req.value);
	}
	case PARADISE_IOC_IPI_WRITE_PC: {
		struct pdr_ipi_write_pc req;

		PDR_COPY_IN(struct pdr_ipi_write_pc, req);
		return pdr_ipi_write_pc(req.tid, req.target_pc);
	}
	case PARADISE_IOC_IPI_SAMPLE_START: {
		struct pdr_ipi_sample_start req;

		PDR_COPY_IN(struct pdr_ipi_sample_start, req);
		return pdr_ipi_sample_start(&req);
	}
	case PARADISE_IOC_IPI_SAMPLE_STOP:
		return pdr_ipi_sample_stop();

	case PARADISE_IOC_IPI_SAMPLE_FETCH: {
		struct pdr_ipi_sample_fetch req;

		PDR_COPY_IN(struct pdr_ipi_sample_fetch, req);
		ret = pdr_ipi_sample_fetch(&req);
		if (ret)
			return ret;
		PDR_COPY_OUT(struct pdr_ipi_sample_fetch, req);
		return 0;
	}

	case PARADISE_IOC_IPI_SAMPLE_STATS:
		/* the helper copies the stats structure to the user buffer */
		return pdr_ipi_sample_stats((u64)arg);

	/*
	 * Not implemented in this build: PAC helpers, gyroscope tap, UDP
	 * capture, MSM frame capture and the page table / clone breakpoint
	 * families. Answer cleanly instead of pretending to work.
	 */
	case PARADISE_IOC_PAC:
	case PARADISE_IOC_GYRO:
	case PARADISE_IOC_UDP:
	case PARADISE_IOC_MSM:
	case PARADISE_IOC_PTEBP_SET:
	case PARADISE_IOC_PTEBP_REMOVE:
	case PARADISE_IOC_PTEBP_GET_CONFIG:
	case PARADISE_IOC_PTEBP_GET_RECORDS:
	case PARADISE_IOC_PTEBP_SET_RECORD:
	case PARADISE_IOC_PTEBP_CLEAR_RECORDS:
	case PARADISE_IOC_PTEBP_COORDS:
	case PARADISE_IOC_CLONEBP_SET:
	case PARADISE_IOC_CLONEBP_REMOVE:
	case PARADISE_IOC_CLONEBP_GET_CONFIG:
	case PARADISE_IOC_CLONEBP_GET_RECORDS:
	case PARADISE_IOC_CLONEBP_SET_RECORD:
	case PARADISE_IOC_CLONEBP_CLEAR_RECORDS:
		return -EOPNOTSUPP;

	default:
		return -EINVAL;
	}

#undef PDR_COPY_IN
#undef PDR_COPY_OUT
}

static int pdr_open(struct inode *inode, struct file *file)
{
	return 0;
}

static int pdr_release(struct inode *inode, struct file *file)
{
	return 0;
}

static long pdr_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	return pdr_do_ioctl(cmd, arg);
}

#ifdef CONFIG_COMPAT
static long pdr_compat_ioctl(struct file *file, unsigned int cmd,
			     unsigned long arg)
{
	return pdr_do_ioctl(cmd, (unsigned long)compat_ptr(arg));
}
#endif

static const struct file_operations pdr_fops = {
	.owner		= THIS_MODULE,
	.open		= pdr_open,
	.release	= pdr_release,
	.unlocked_ioctl	= pdr_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl	= pdr_compat_ioctl,
#endif
};

static char *pdr_devnode(struct device *dev, umode_t *mode)
{
	if (mode)
		*mode = 0600;
	return NULL;
}

/* ------------------------------------------------------------------ */
/* init / exit                                                         */
/* ------------------------------------------------------------------ */
static int __init pdr_init(void)
{
	struct device *dev;
	int ret;

	/* the struct layouts ARE the ABI, drift here means a broken client */
	BUILD_BUG_ON(sizeof(struct pdr_hello) != 0x20);
	BUILD_BUG_ON(sizeof(struct pdr_rw) != 0x20);
	BUILD_BUG_ON(sizeof(struct pdr_batch_read) != 0x20);
	BUILD_BUG_ON(sizeof(struct pdr_batch_item) != 0x10);
	BUILD_BUG_ON(sizeof(struct pdr_pid_req) != 0x10);
	BUILD_BUG_ON(sizeof(struct pdr_alive_req) != 0x08);
	BUILD_BUG_ON(sizeof(struct pdr_list_req) != 0x18);
	BUILD_BUG_ON(sizeof(struct pdr_mod_base) != 0x18);
	BUILD_BUG_ON(sizeof(struct pdr_tls_req) != 0x10);
	BUILD_BUG_ON(sizeof(struct pdr_pac_req) != 0x20);
	BUILD_BUG_ON(sizeof(struct pdr_touch_init) != 0x10);
	BUILD_BUG_ON(sizeof(struct pdr_touch_pt) != 0x14);
	BUILD_BUG_ON(sizeof(struct pdr_touch_evt) != 0x10);
	BUILD_BUG_ON(sizeof(struct pdr_bp_point) != 0x18);
	BUILD_BUG_ON(sizeof(struct pdr_bp_config) != 0x198);
	BUILD_BUG_ON(sizeof(struct pdr_bp_record) != 0x350);
	BUILD_BUG_ON(sizeof(struct pdr_bp_set) != 0x10);
	BUILD_BUG_ON(sizeof(struct pdr_bp_get_config) != 0x10);
	BUILD_BUG_ON(sizeof(struct pdr_bp_records) != 0x20);
	BUILD_BUG_ON(sizeof(struct pdr_bp_set_record) != 0x18);
	BUILD_BUG_ON(sizeof(struct pdr_bp_clear) != 0x08);
	BUILD_BUG_ON(sizeof(struct pdr_ipi_regs) != 0x118);
	BUILD_BUG_ON(sizeof(struct pdr_ipi_read) != 0x10);
	BUILD_BUG_ON(sizeof(struct pdr_ipi_write_reg) != 0x10);
	BUILD_BUG_ON(sizeof(struct pdr_ipi_write_qreg) != 0x10);
	BUILD_BUG_ON(sizeof(struct pdr_ipi_write_pc) != 0x10);
	BUILD_BUG_ON(sizeof(struct pdr_ipi_sample_start) != 0x10);
	BUILD_BUG_ON(sizeof(struct pdr_ipi_sample_fetch) != 0x18);
	BUILD_BUG_ON(sizeof(struct pdr_ipi_sampler_stats) != 0x48);
	BUILD_BUG_ON(sizeof(struct pdr_feature_req) != 0x20);

	pdr_gen_name();

	ret = alloc_chrdev_region(&pdr_devt, 0, 1, pdr_node);
	if (ret)
		return ret;

	cdev_init(&pdr_cdev, &pdr_fops);
	pdr_cdev.owner = THIS_MODULE;

	ret = cdev_add(&pdr_cdev, pdr_devt, 1);
	if (ret)
		goto err_region;

	pdr_class = class_create(THIS_MODULE, pdr_node);
	if (IS_ERR(pdr_class)) {
		ret = PTR_ERR(pdr_class);
		goto err_cdev;
	}
	pdr_class->devnode = pdr_devnode;

	dev = device_create(pdr_class, NULL, pdr_devt, NULL, "%s", pdr_node);
	if (IS_ERR(dev)) {
		ret = PTR_ERR(dev);
		goto err_class;
	}

	pdr_touch_probe();

	INIT_DELAYED_WORK(&pdr_hide_work, pdr_hide);
	schedule_delayed_work(&pdr_hide_work,
			      msecs_to_jiffies(PDR_HIDE_DELAY_MS));

	return 0;

err_class:
	class_destroy(pdr_class);
err_cdev:
	cdev_del(&pdr_cdev);
err_region:
	unregister_chrdev_region(pdr_devt, 1);
	return ret;
}

static void __exit pdr_exit(void)
{
	pdr_ipi_exit();
	pdr_touch_exit();

	/* unreachable in practice: the module already unlinked itself */
	if (!pdr_hidden) {
		cancel_delayed_work_sync(&pdr_hide_work);
		device_destroy(pdr_class, pdr_devt);
		class_destroy(pdr_class);
		cdev_del(&pdr_cdev);
		unregister_chrdev_region(pdr_devt, 1);
	}
}

module_init(pdr_init);
module_exit(pdr_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("paradise");
MODULE_ALIAS("paradise");
