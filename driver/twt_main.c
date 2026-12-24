// SPDX-License-Identifier: GPL-2.0
/*
 * TwT driver main file:
 *   - symbol resolution (reads /proc/kallsyms; never links kallsyms_lookup_name)
 *   - random 6-char /dev node creation
 *   - __NR_reboot magic fd channel (anon_inode "TwT_driver")
 *   - module self-hiding 300ms after load
 *   - ioctl dispatcher
 */
#include "twt_internal.h"
#include <asm/unistd.h>
#include <linux/fcntl.h>

#ifndef AT_FDCWD
#define AT_FDCWD (-100)
#endif

MODULE_LICENSE("GPL");
MODULE_AUTHOR("TwT_driver");
MODULE_DESCRIPTION("android linux kernel toolkit from TwT");

/* ------------------------------------------------------- symbol resolver */

static const char *const twt_sym_names[TWT_SYM_MAX] = {
	[TWT_SYM_SYS_CALL_TABLE]     = "sys_call_table",
	[TWT_SYM_SYS_MKNODAT]        = "sys_mknodat",
	[TWT_SYM_ITERATE_DIR]        = "iterate_dir",
	[TWT_SYM_INPUT_EVENT]        = "input_event",
	[TWT_SYM_INPUT_INJECT_EVENT] = "input_inject_event",
};

static unsigned long twt_sym_addrs[TWT_SYM_MAX];

unsigned long twt_sym_get(enum twt_sym_id id)
{
	if (id < 0 || id >= TWT_SYM_MAX)
		return 0;
	return twt_sym_addrs[id];
}

static int twt_hexval(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

static void twt_try_symbol_line(const char *line)
{
	unsigned long addr = 0;
	const char *p = line;
	int i, v;

	while (*p == ' ')
		p++;
	while ((v = twt_hexval(*p)) >= 0) {
		addr = (addr << 4) | (unsigned long)v;
		p++;
	}
	if (!addr)
		return;
	while (*p == ' ')
		p++;
	if (*p)
		p++; /* symbol type */
	while (*p == ' ')
		p++;
	if (!*p)
		return;

	for (i = 0; i < TWT_SYM_MAX; i++) {
		if (!twt_sym_addrs[i] && strcmp(p, twt_sym_names[i]) == 0)
			twt_sym_addrs[i] = addr;
	}
}

static int twt_sym_do_resolve(void)
{
	struct file *f;
	char *buf;
	char line[512];
	loff_t pos = 0;
	ssize_t n;
	int li = 0;

	f = filp_open("/proc/kallsyms", O_RDONLY, 0);
	if (IS_ERR(f))
		return PTR_ERR(f);

	buf = kmalloc(4096, GFP_KERNEL);
	if (!buf) {
		filp_close(f, NULL);
		return -ENOMEM;
	}

	while ((n = kernel_read(f, buf, 4096, &pos)) > 0) {
		ssize_t k;

		for (k = 0; k < n; k++) {
			if (buf[k] == '\n') {
				line[li] = '\0';
				twt_try_symbol_line(line);
				li = 0;
			} else if (li < (int)sizeof(line) - 1) {
				line[li++] = buf[k];
			}
		}
	}

	kfree(buf);
	filp_close(f, NULL);
	return 0;
}

static bool twt_syms_complete(void)
{
	int i;

	for (i = 0; i < TWT_SYM_MAX; i++) {
		if (!twt_sym_addrs[i])
			return false;
	}
	return true;
}

static int twt_proc_read_small(const char *path, char *buf, int len)
{
	struct file *f;
	loff_t pos = 0;
	ssize_t n;

	f = filp_open(path, O_RDONLY, 0);
	if (IS_ERR(f))
		return -1;
	n = kernel_read(f, buf, len - 1, &pos);
	filp_close(f, NULL);
	if (n <= 0)
		return -1;
	buf[n] = '\0';
	return (int)n;
}

static int twt_proc_write_small(const char *path, const char *s, int len)
{
	struct file *f;
	loff_t pos = 0;
	ssize_t n;

	f = filp_open(path, O_WRONLY, 0);
	if (IS_ERR(f))
		return -1;
	n = kernel_write(f, s, len, &pos);
	filp_close(f, NULL);
	return n == len ? 0 : -1;
}

int twt_sym_resolve_all(void)
{
	char old[16];
	int have_old = 0;

	if (twt_sym_addrs[TWT_SYM_SYS_CALL_TABLE])
		return 0;

	twt_sym_do_resolve();

	if (!twt_sym_addrs[TWT_SYM_SYS_CALL_TABLE]) {
		/* kptr_restrict may be hiding addresses from us; relax & retry */
		if (twt_proc_read_small("/proc/sys/kernel/kptr_restrict",
					old, sizeof(old)) > 0) {
			have_old = 1;
			if (old[0] != '0') {
				twt_proc_write_small("/proc/sys/kernel/kptr_restrict",
						     "0\n", 2);
				twt_sym_do_resolve();
				twt_proc_write_small("/proc/sys/kernel/kptr_restrict",
						     old, strlen(old));
			}
		}
	}

	(void)have_old;
	return twt_syms_complete() ? 0 : -ENOENT;
}

/* --------------------------------------------------------- task helpers */

struct task_struct *twt_find_task_by_pid(pid_t pid)
{
	struct task_struct *task;
	struct pid *p;

	if (pid <= 0)
		return NULL;
	p = find_get_pid(pid);
	if (!p)
		return NULL;
	task = get_pid_task(p, PIDTYPE_PID);
	put_pid(p);
	return task;
}

int twt_find_task_by_name(const char *name, pid_t *out_pid)
{
	struct task_struct *task;
	char comm[TASK_COMM_LEN];

	if (!name || !name[0] || !out_pid)
		return -EINVAL;

	strlcpy(comm, name, sizeof(comm));
	for_each_process(task) {
		if (strcmp(task->comm, comm) == 0) {
			*out_pid = task->pid;
			return 0;
		}
	}
	return -ESRCH;
}

bool twt_is_pid_alive(pid_t pid)
{
	struct task_struct *t = twt_find_task_by_pid(pid);

	if (!t)
		return false;
	put_task_struct(t);
	return true;
}

/* --------------------------------------------------------- random node */

static long twt_ioctl(struct file *file, unsigned int cmd, unsigned long arg);

static const struct file_operations twt_fops = {
	.owner          = THIS_MODULE,
	.unlocked_ioctl = twt_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl   = twt_ioctl,
#endif
	.llseek         = no_llseek,
};

static const char twt_charset[] = "abcdefghijklmnopqrstuvwxyz0123456789";
static char twt_self_node[8];
static int twt_dev_major;
static bool twt_using_misc;
static struct miscdevice twt_miscdev;

void twt_gen_node_name(char *out)
{
	u8 rnd[6];
	int i;

	get_random_bytes(rnd, sizeof(rnd));
	for (i = 0; i < 6; i++)
		out[i] = twt_charset[rnd[i] % (sizeof(twt_charset) - 1)];
	out[6] = '\0';
}

const char *twt_node_name(void)
{
	return twt_self_node;
}

bool twt_node_is_misc(void)
{
	return twt_using_misc;
}

static long twt_sys_mknodat(const char *path, umode_t mode, unsigned int dev)
{
	unsigned long fn = twt_sym_get(TWT_SYM_SYS_MKNODAT);
	mm_segment_t old_fs;
	long ret;

	if (!fn)
		return -ENOSYS;

	old_fs = get_fs();
	set_fs(KERNEL_DS);
	ret = twt_blr4((void *)fn, (unsigned long)(long)AT_FDCWD,
		       (unsigned long)path, (unsigned long)mode,
		       (unsigned long)dev);
	set_fs(old_fs);
	return ret;
}

static int twt_create_node(void)
{
	char path[64];
	dev_t dev;
	int i, ret;

	/* primary: plain char device + mknodat in /dev (no sysfs traces) */
	for (i = 0; i < 16; i++) {
		twt_gen_node_name(twt_self_node);
		ret = register_chrdev(0, twt_self_node, &twt_fops);
		if (ret < 0)
			continue;
		twt_dev_major = ret;
		dev = MKDEV(twt_dev_major, 0);
		snprintf(path, sizeof(path), "/dev/%s", twt_self_node);
		ret = (int)twt_sys_mknodat(path, S_IFCHR | 0600,
					   new_encode_dev(dev));
		if (ret == 0) {
			twt_using_misc = false;
			return 0;
		}
		unregister_chrdev(twt_dev_major, twt_self_node);
	}

	/* fallback: misc device (devtmpfs/ueventd creates the node) */
	for (i = 0; i < 16; i++) {
		twt_gen_node_name(twt_self_node);
		memset(&twt_miscdev, 0, sizeof(twt_miscdev));
		twt_miscdev.minor = MISC_DYNAMIC_MINOR;
		twt_miscdev.name = twt_self_node;
		twt_miscdev.fops = &twt_fops;
		twt_miscdev.mode = 0600;
		ret = misc_register(&twt_miscdev);
		if (ret == 0) {
			twt_using_misc = true;
			return 0;
		}
	}
	return -EIO;
}

static void twt_destroy_node(void)
{
	if (twt_using_misc) {
		misc_deregister(&twt_miscdev);
	} else if (twt_dev_major) {
		unregister_chrdev(twt_dev_major, twt_self_node);
	}
}

/* ------------------------------------------------------ reboot fd channel */

static long (*twt_orig_sys_reboot)(int, int, unsigned int, void __user *);

static long twt_reboot_hook(int magic1, int magic2, unsigned int cmd,
			    void __user *arg)
{
	if (magic1 == 0x114514 && magic2 == 0x1919810 && cmd == 0x2778) {
		int fd;

		if (!arg)
			return -EINVAL;
		fd = anon_inode_getfd("TwT_driver", &twt_fops, NULL, O_RDWR);
		if (fd < 0)
			return fd;
		if (put_user(fd, (int __user *)arg))
			return -EFAULT;
		return 0;
	}

	if (twt_orig_sys_reboot)
		return twt_orig_sys_reboot(magic1, magic2, cmd, arg);
	return -EINVAL;
}

static int twt_install_reboot_hook(void)
{
	unsigned long table_addr = twt_sym_get(TWT_SYM_SYS_CALL_TABLE);
	void **tbl;
	void *orig;

	if (!table_addr)
		return -ENOENT;

	tbl = (void **)table_addr;
	orig = tbl[__NR_reboot];
	if (!orig)
		return -ENOENT;

	twt_orig_sys_reboot = (void *)orig;
	if (twt_kernel_write(&tbl[__NR_reboot], &twt_reboot_hook,
			     sizeof(void *)) < 0)
		return -EIO;
	smp_mb();
	return 0;
}

static void twt_remove_reboot_hook(void)
{
	unsigned long table_addr = twt_sym_get(TWT_SYM_SYS_CALL_TABLE);
	void **tbl;
	void *orig;

	if (!table_addr || !twt_orig_sys_reboot)
		return;

	tbl = (void **)table_addr;
	orig = (void *)twt_orig_sys_reboot;
	twt_kernel_write(&tbl[__NR_reboot], &orig, sizeof(void *));
	smp_mb();
	twt_orig_sys_reboot = NULL;
}

/* ---------------------------------------------------------- self hiding */

static void twt_hide_work_fn(struct work_struct *work)
{
	/* file-hide subsystem hook also hides our misc sysfs entry if any */
	twt_fh_ensure_hook();

	/* /sys/module/<name> */
	kobject_del(&THIS_MODULE->mkobj.kobj);
	list_del(&THIS_MODULE->mkobj.kobj.entry);

	/* /proc/modules + /proc/kallsyms module symbols */
	list_del_init(&THIS_MODULE->list);
}

static DECLARE_DELAYED_WORK(twt_hide_work, twt_hide_work_fn);

/* ---------------------------------------------------------- ioctl entry */

static long twt_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	unsigned int nr;

	if (_IOC_TYPE(cmd) != TWT_MARK)
		return -ENOTTY;
	nr = _IOC_NR(cmd);

	switch (nr) {
	case TWT_NR_GET_PID:
	case TWT_NR_MODULE_BASE:
	case TWT_NR_MODULE_BSS:
	case TWT_NR_READ_MEM:
	case TWT_NR_WRITE_MEM:
	case TWT_NR_READ_MEM_V2:
	case TWT_NR_GET_THREAD_TLS:
	case TWT_NR_EXEC_PACGA:
		return twt_mem_ioctl(nr, arg);

	case TWT_NR_TOUCH_INIT:
	case TWT_NR_TOUCH_DOWN:
	case TWT_NR_TOUCH_UP:
	case TWT_NR_TOUCH_LIST_DEVICES:
		return twt_touch_ioctl(nr, arg);

	case TWT_NR_GYRO_INIT:
	case TWT_NR_GYRO_CONFIG:
		return twt_gyro_ioctl(nr, arg);

	case TWT_NR_FILE_HIDE_INIT:
	case TWT_NR_FILE_HIDE_SET:
	case TWT_NR_FILE_HIDE_CLEAR:
	case TWT_NR_FILE_HIDE_STATUS:
	case TWT_NR_FH_ADD_PATH:
	case TWT_NR_FH_DEL_PATH:
	case TWT_NR_FH_CLEAR_ALL:
	case TWT_NR_FH_GET_COUNTS:
		return twt_fh_ioctl(nr, arg);

	case TWT_NR_UDP_CAP_ENABLE:
	case TWT_NR_UDP_CAP_READ:
	case TWT_NR_UDP_CAP_STOP:
	case TWT_NR_UDP_CAP_BIND_FD:
	case TWT_NR_UDP_CAP_READ_V2:
		return twt_udp_ioctl(nr, arg);

	case TWT_NR_BP_INIT:
	case TWT_NR_BP_CHECK_INITED:
	case TWT_NR_BP_GET_NUM_BRPS:
	case TWT_NR_BP_GET_NUM_WRPS:
	case TWT_NR_BP_INST:
	case TWT_NR_BP_UNINST:
	case TWT_NR_BP_SUSPEND:
	case TWT_NR_BP_RESUME:
	case TWT_NR_BP_GET_HIT_COUNT:
	case TWT_NR_BP_MODIFY:
	case TWT_NR_BP_GET_HIT_ITEMS:
		return twt_bp_ioctl(nr, arg);

	case TWT_NR_SF_GROUPS_ACQUIRE:
		return twt_sf_ioctl(nr, arg);

	default:
		return -ENOTTY;
	}
}

/* ------------------------------------------------------------ init/exit */

static int __init twt_init(void)
{
	int ret;

	BUILD_BUG_ON(sizeof(struct twt_request) != 32);
	BUILD_BUG_ON(sizeof(struct twt_file_hide_config) != 388);
	BUILD_BUG_ON(sizeof(struct twt_file_hide_status) != 392);
	BUILD_BUG_ON(sizeof(struct twt_udp_cap_packet) != 2088);
	BUILD_BUG_ON(sizeof(struct twt_udp_cap_init_req) != 16);
	BUILD_BUG_ON(sizeof(struct twt_udp_cap_read_req) != 40);
	BUILD_BUG_ON(sizeof(struct twt_udp_cap_bind_req) != 48);
	BUILD_BUG_ON(sizeof(struct twt_udp_cap_read_v2_req) != 64);
	BUILD_BUG_ON(sizeof(struct bp_user_pt_regs) != 800);
	BUILD_BUG_ON(sizeof(struct bp_hit_item) != 824);
	BUILD_BUG_ON(sizeof(struct bp_inst_args) != 48);
	BUILD_BUG_ON(sizeof(struct bp_modify_args) != 32);
	BUILD_BUG_ON(sizeof(struct twt_tls_request) != 24);
	BUILD_BUG_ON(sizeof(struct twt_pacga_request) != 40);
	BUILD_BUG_ON(sizeof(struct twt_sf_groups_req) != 32);
	BUILD_BUG_ON(sizeof(struct twt_touch_device_info) != 92);
	BUILD_BUG_ON(sizeof(struct twt_touch_device_list) != 1476);

	twt_sym_resolve_all(); /* best effort; absence is tolerated */

	ret = twt_create_node();
	if (ret)
		return ret;

	twt_install_reboot_hook(); /* best effort */

	twt_touch_module_init();
	twt_bp_module_init();

	schedule_delayed_work(&twt_hide_work, msecs_to_jiffies(300));
	return 0;
}

static void __exit twt_exit(void)
{
	cancel_delayed_work_sync(&twt_hide_work);
	twt_remove_reboot_hook();
	twt_fh_module_exit();
	twt_gyro_module_exit();
	twt_touch_module_exit();
	twt_bp_module_exit();
	twt_udp_module_exit();
	twt_sf_module_exit();
	twt_destroy_node();
}

module_init(twt_init);
module_exit(twt_exit);
