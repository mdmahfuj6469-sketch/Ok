/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _TWT_INTERNAL_H
#define _TWT_INTERNAL_H

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/file.h>
#include <linux/fdtable.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/sched/mm.h>
#include <linux/sched/task.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/mm.h>
#include <linux/mm_types.h>
#include <linux/vmalloc.h>
#include <linux/ioctl.h>
#include <linux/string.h>
#include <linux/spinlock.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>
#include <linux/delay.h>
#include <linux/ktime.h>
#include <linux/pid.h>
#include <linux/rcupdate.h>
#include <linux/random.h>
#include <linux/jiffies.h>
#include <linux/miscdevice.h>
#include <linux/anon_inodes.h>
#include <linux/kdev_t.h>
#include <linux/mman.h>
#include <linux/uio.h>
#include <linux/namei.h>
#include <linux/dcache.h>
#include <linux/hw_breakpoint.h>
#include <linux/perf_event.h>
#include <linux/cred.h>
#include <linux/input.h>
#include <linux/poll.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/cred.h>

#include <asm/cacheflush.h>
#include <asm/memory.h>
#include <asm/pgtable.h>
#include <asm/set_memory.h>
#include <asm/ptrace.h>
#include <asm/processor.h>
#include <linux/irqflags.h>

#include "twt_abi.h"

#if defined(CONFIG_ARM64)
#define TWT_ARCH_ARM64 1
#endif

/* ---------------------------------------------------------- symbol table */

enum twt_sym_id {
	TWT_SYM_SYS_CALL_TABLE = 0,
	TWT_SYM_SYS_MKNODAT,
	TWT_SYM_ITERATE_DIR,
	TWT_SYM_INPUT_EVENT,
	TWT_SYM_INPUT_INJECT_EVENT,
	TWT_SYM_MAX
};

unsigned long twt_sym_get(enum twt_sym_id id);
int twt_sym_resolve_all(void);

/* ---------------------------------------------------------- hook engine */

struct twt_hook {
	unsigned long target;
	void *replace;
	void *tramp;
	u32 saved[4];
	int installed;
};

int twt_hook_install(struct twt_hook *h, unsigned long target, void *replace);
void twt_hook_remove(struct twt_hook *h);
int twt_kernel_write(void *addr, const void *src, size_t len);
void twt_sync_icache(void *start, size_t len);

long twt_blr2(void *fn, unsigned long a0, unsigned long a1);
long twt_blr4(void *fn, unsigned long a0, unsigned long a1,
	      unsigned long a2, unsigned long a3);

/* ------------------------------------------------------------- helpers */

struct task_struct *twt_find_task_by_pid(pid_t pid);
int twt_find_task_by_name(const char *name, pid_t *out_pid);
void twt_gen_node_name(char *out /* >= 8 bytes */);
const char *twt_node_name(void);
bool twt_node_is_misc(void);
bool twt_is_pid_alive(pid_t pid);

/* --------------------------------------------------------- subsystem ioc */

long twt_mem_ioctl(unsigned int nr, unsigned long arg);
long twt_touch_ioctl(unsigned int nr, unsigned long arg);
long twt_gyro_ioctl(unsigned int nr, unsigned long arg);
long twt_fh_ioctl(unsigned int nr, unsigned long arg);
long twt_udp_ioctl(unsigned int nr, unsigned long arg);
long twt_bp_ioctl(unsigned int nr, unsigned long arg);
long twt_sf_ioctl(unsigned int nr, unsigned long arg);

int twt_touch_module_init(void);
void twt_touch_module_exit(void);
int twt_gyro_module_init(void);
void twt_gyro_module_exit(void);
int twt_bp_module_init(void);
void twt_bp_module_exit(void);

int twt_fh_ensure_hook(void);
void twt_fh_module_exit(void);
void twt_udp_module_exit(void);
void twt_sf_module_exit(void);

/* ioctl command numbers (shared between dispatcher and subsystems) */
#define TWT_NR_GET_PID            0
#define TWT_NR_MODULE_BASE        1
#define TWT_NR_MODULE_BSS         3
#define TWT_NR_READ_MEM           4
#define TWT_NR_WRITE_MEM          5
#define TWT_NR_READ_MEM_V2        11
#define TWT_NR_TOUCH_INIT         6
#define TWT_NR_TOUCH_DOWN         7
#define TWT_NR_TOUCH_UP           8
#define TWT_NR_TOUCH_LIST_DEVICES 14
#define TWT_NR_GYRO_INIT          9
#define TWT_NR_GYRO_CONFIG        10
#define TWT_NR_GET_THREAD_TLS     12
#define TWT_NR_EXEC_PACGA         13
#define TWT_NR_FILE_HIDE_INIT     34
#define TWT_NR_FILE_HIDE_SET      31
#define TWT_NR_FILE_HIDE_CLEAR    32
#define TWT_NR_FILE_HIDE_STATUS   33
#define TWT_NR_FH_ADD_PATH        40
#define TWT_NR_FH_DEL_PATH        41
#define TWT_NR_FH_CLEAR_ALL       49
#define TWT_NR_FH_GET_COUNTS      50
#define TWT_NR_UDP_CAP_ENABLE     60
#define TWT_NR_UDP_CAP_READ       61
#define TWT_NR_UDP_CAP_STOP       62
#define TWT_NR_UDP_CAP_BIND_FD    63
#define TWT_NR_UDP_CAP_READ_V2    64
#define TWT_NR_BP_INIT            19
#define TWT_NR_BP_CHECK_INITED    30
#define TWT_NR_BP_GET_NUM_BRPS    20
#define TWT_NR_BP_GET_NUM_WRPS    21
#define TWT_NR_BP_INST            22
#define TWT_NR_BP_UNINST          23
#define TWT_NR_BP_SUSPEND         24
#define TWT_NR_BP_RESUME          25
#define TWT_NR_BP_GET_HIT_COUNT   26
#define TWT_NR_BP_MODIFY          27
#define TWT_NR_BP_GET_HIT_ITEMS   28
#define TWT_NR_SF_GROUPS_ACQUIRE  70

#endif /* _TWT_INTERNAL_H */
