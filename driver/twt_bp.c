// SPDX-License-Identifier: GPL-2.0
/*
 * Hardware breakpoint / watchpoint subsystem (ARM64 DBGBCR/DBGWCR via the
 * perf hw_breakpoint API).  Optional register rewrite and hit recording.
 */
#include "twt_internal.h"
#include <asm/fpsimd.h>

#define TWT_BP_MAX   16
#define TWT_BP_HITS  32

struct twt_bp_slot {
	bool used;
	u64 handle;
	struct perf_event *event;
	struct task_struct *task;
	u64 addr;
	u32 bp_type;
	u32 bp_len;
	u32 flags;
	u64 reg_mask;
	u64 fp_mask;
	struct bp_user_pt_regs set_regs;
	spinlock_t lock;
	u64 hit_total;
	struct bp_hit_item *hits;
	u32 hit_head;
	u32 hit_count;
	bool enabled;
};

static struct {
	struct mutex lock;
	bool inited;
	struct twt_bp_slot slots[TWT_BP_MAX];
} twt_bp = {
	.lock = __MUTEX_INITIALIZER(twt_bp.lock),
};

static void twt_bp_handler(struct perf_event *event,
			   struct perf_sample_data *data,
			   struct pt_regs *regs)
{
	struct twt_bp_slot *s = event->overflow_handler_context;
	unsigned long flags;
	u64 reg_mask, fp_mask;
	int i;

	if (!s || !regs)
		return;

	reg_mask = READ_ONCE(s->reg_mask);
	fp_mask = READ_ONCE(s->fp_mask);

	if (reg_mask) {
		for (i = 0; i < 31; i++) {
			if (reg_mask & (1ULL << i))
				regs->regs[i] = s->set_regs.regs[i];
		}
		if (reg_mask & REG_MODIFY_SP)
			regs->sp = s->set_regs.sp;
		if (reg_mask & REG_MODIFY_PC)
			regs->pc = s->set_regs.pc;
		if (reg_mask & REG_MODIFY_PSTATE)
			regs->pstate = s->set_regs.pstate;
	}

	if (fp_mask) {
		struct fpsimd_state *fps = &current->thread.fpsimd_state;

		for (i = 0; i < 32; i++) {
			if (fp_mask & (1ULL << i))
				fps->vregs[i] = s->set_regs.vregs[i];
		}
	}

	spin_lock_irqsave(&s->lock, flags);
	s->hit_total++;
	if ((s->flags & BP_FLAG_RECORD) && s->hits) {
		struct bp_hit_item *it = &s->hits[s->hit_head % TWT_BP_HITS];

		memset(it, 0, sizeof(*it));
		it->task_id = current->pid;
		it->hit_addr = s->addr;
		it->hit_time = ktime_get_ns();
		for (i = 0; i < 31; i++)
			it->regs_info.regs[i] = regs->regs[i];
		it->regs_info.sp = regs->sp;
		it->regs_info.pc = regs->pc;
		it->regs_info.pstate = regs->pstate;
		it->regs_info.orig_x0 = regs->orig_x0;
		it->regs_info.syscallno = (u64)(s32)regs->syscallno;
		for (i = 0; i < 32; i++)
			it->regs_info.vregs[i] = current->thread.fpsimd_state.vregs[i];
		s->hit_head++;
		if (s->hit_count < TWT_BP_HITS)
			s->hit_count++;
	}
	spin_unlock_irqrestore(&s->lock, flags);
}

static struct twt_bp_slot *twt_bp_slot_by_handle(u64 handle)
{
	if (handle == 0 || handle > TWT_BP_MAX)
		return NULL;
	if (!twt_bp.slots[handle - 1].used)
		return NULL;
	return &twt_bp.slots[handle - 1];
}

static u64 twt_read_id_aa64dfr0(void)
{
	u64 v;

	asm volatile("mrs %0, id_aa64dfr0_el1" : "=r"(v));
	return v;
}

static long twt_bp_inst(unsigned long arg)
{
	struct bp_inst_args args;
	struct twt_bp_slot *s = NULL;
	struct perf_event_attr attr;
	struct task_struct *task;
	struct perf_event *ev;
	int i, ret = 0;

	if (copy_from_user(&args, (void __user *)arg, sizeof(args)))
		return -EFAULT;
	if (args.pid <= 0 || !args.addr)
		return -EINVAL;
	if (args.bp_type != HW_BREAKPOINT_X && args.bp_type != HW_BREAKPOINT_R &&
	    args.bp_type != HW_BREAKPOINT_W &&
	    args.bp_type != HW_BREAKPOINT_RW)
		return -EINVAL;

	mutex_lock(&twt_bp.lock);

	for (i = 0; i < TWT_BP_MAX; i++) {
		if (!twt_bp.slots[i].used) {
			s = &twt_bp.slots[i];
			break;
		}
	}
	if (!s) {
		mutex_unlock(&twt_bp.lock);
		return -ENOSPC;
	}

	memset(s, 0, sizeof(*s));
	spin_lock_init(&s->lock);
	s->used = true;
	s->handle = (u64)(i + 1);
	s->hits = vzalloc(sizeof(struct bp_hit_item) * TWT_BP_HITS);
	if (!s->hits) {
		s->used = false;
		mutex_unlock(&twt_bp.lock);
		return -ENOMEM;
	}

	s->addr = args.addr;
	s->bp_type = args.bp_type;
	s->bp_len = (args.bp_type == HW_BREAKPOINT_X) ? 4 : args.bp_len;
	if (s->bp_len == 0)
		s->bp_len = 8;
	s->flags = args.flags;
	s->reg_mask = args.reg_modify_mask;
	s->fp_mask = args.fp_reg_modify_mask;
	if (args.regs_to_set_ptr) {
		if (copy_from_user(&s->set_regs,
				   (void __user *)(uintptr_t)args.regs_to_set_ptr,
				   sizeof(s->set_regs))) {
			vfree(s->hits);
			s->hits = NULL;
			s->used = false;
			mutex_unlock(&twt_bp.lock);
			return -EFAULT;
		}
	}

	task = twt_find_task_by_pid(args.pid);
	if (!task) {
		vfree(s->hits);
		s->hits = NULL;
		s->used = false;
		mutex_unlock(&twt_bp.lock);
		return -ESRCH;
	}
	s->task = task;

	hw_breakpoint_init(&attr);
	attr.bp_addr = args.addr;
	attr.bp_len = s->bp_len;
	attr.bp_type = args.bp_type;
	attr.disabled = 0;
	attr.exclude_kernel = 1;
	attr.exclude_hv = 1;

	ev = register_user_hw_breakpoint(&attr, twt_bp_handler, s, task);
	if (IS_ERR(ev)) {
		ret = PTR_ERR(ev);
		put_task_struct(task);
		s->task = NULL;
		vfree(s->hits);
		s->hits = NULL;
		s->used = false;
		mutex_unlock(&twt_bp.lock);
		return ret;
	}
	s->event = ev;
	s->enabled = true;

	args.addr = s->handle;
	mutex_unlock(&twt_bp.lock);

	if (copy_to_user((void __user *)arg, &args, sizeof(args)))
		return -EFAULT;
	return 0;
}

static long twt_bp_uninst(unsigned long arg)
{
	u64 handle;
	struct twt_bp_slot *s;

	if (copy_from_user(&handle, (void __user *)arg, sizeof(handle)))
		return -EFAULT;

	mutex_lock(&twt_bp.lock);
	s = twt_bp_slot_by_handle(handle);
	if (!s) {
		mutex_unlock(&twt_bp.lock);
		return -ENOENT;
	}
	if (s->event)
		unregister_hw_breakpoint(s->event);
	s->event = NULL;
	if (s->task) {
		put_task_struct(s->task);
		s->task = NULL;
	}
	vfree(s->hits);
	s->hits = NULL;
	s->used = false;
	mutex_unlock(&twt_bp.lock);
	return 0;
}

static long twt_bp_set_enabled(unsigned long arg, bool enable)
{
	u64 handle;
	struct twt_bp_slot *s;
	struct perf_event_attr attr;
	int ret = 0;

	if (copy_from_user(&handle, (void __user *)arg, sizeof(handle)))
		return -EFAULT;

	mutex_lock(&twt_bp.lock);
	s = twt_bp_slot_by_handle(handle);
	if (!s || !s->event) {
		mutex_unlock(&twt_bp.lock);
		return -ENOENT;
	}
	hw_breakpoint_init(&attr);
	attr.bp_addr = s->addr;
	attr.bp_len = s->bp_len;
	attr.bp_type = s->bp_type;
	attr.disabled = enable ? 0 : 1;
	attr.exclude_kernel = 1;
	attr.exclude_hv = 1;
	ret = modify_user_hw_breakpoint(s->event, &attr);
	if (ret == 0)
		s->enabled = enable;
	mutex_unlock(&twt_bp.lock);
	return ret;
}

static long twt_bp_modify(unsigned long arg)
{
	struct bp_modify_args args;
	struct twt_bp_slot *s;
	struct bp_user_pt_regs regs;

	if (copy_from_user(&args, (void __user *)arg, sizeof(args)))
		return -EFAULT;
	memset(&regs, 0, sizeof(regs));
	if (args.regs_to_set_ptr) {
		if (copy_from_user(&regs,
				   (void __user *)(uintptr_t)args.regs_to_set_ptr,
				   sizeof(regs)))
			return -EFAULT;
	}

	mutex_lock(&twt_bp.lock);
	s = twt_bp_slot_by_handle(args.handle);
	if (!s) {
		mutex_unlock(&twt_bp.lock);
		return -ENOENT;
	}
	s->set_regs = regs;
	smp_wmb();
	WRITE_ONCE(s->reg_mask, args.reg_modify_mask);
	WRITE_ONCE(s->fp_mask, args.fp_reg_modify_mask);
	mutex_unlock(&twt_bp.lock);
	return 0;
}

static long twt_bp_get_hit_count(unsigned long arg)
{
	struct bp_get_hit_count_arg a;
	struct twt_bp_slot *s;
	unsigned long flags;

	if (copy_from_user(&a, (void __user *)arg, sizeof(a)))
		return -EFAULT;

	mutex_lock(&twt_bp.lock);
	s = twt_bp_slot_by_handle(a.handle);
	if (!s) {
		mutex_unlock(&twt_bp.lock);
		return -ENOENT;
	}
	spin_lock_irqsave(&s->lock, flags);
	a.hit_total_count = s->hit_total;
	a.hit_item_arr_count = s->hit_count;
	spin_unlock_irqrestore(&s->lock, flags);
	mutex_unlock(&twt_bp.lock);

	if (copy_to_user((void __user *)arg, &a, sizeof(a)))
		return -EFAULT;
	return 0;
}

static long twt_bp_get_hit_items(unsigned long arg)
{
	struct bp_get_hit_items_args a;
	struct twt_bp_slot *s;
	struct bp_hit_item *tmp;
	unsigned long flags;
	u32 count, start, i;
	size_t max_items;
	long ret = 0;

	if (copy_from_user(&a, (void __user *)arg, sizeof(a)))
		return -EFAULT;
	if (!a.user_buffer_ptr || !a.max_bytes)
		return -EINVAL;

	max_items = a.max_bytes / sizeof(struct bp_hit_item);
	if (max_items == 0)
		return -EINVAL;
	if (max_items > TWT_BP_HITS)
		max_items = TWT_BP_HITS;

	mutex_lock(&twt_bp.lock);
	s = twt_bp_slot_by_handle(a.handle);
	if (!s || !s->hits) {
		mutex_unlock(&twt_bp.lock);
		return -ENOENT;
	}

	tmp = vmalloc(sizeof(*tmp) * max_items);
	if (!tmp) {
		mutex_unlock(&twt_bp.lock);
		return -ENOMEM;
	}

	spin_lock_irqsave(&s->lock, flags);
	count = s->hit_count;
	if (count > max_items)
		count = (u32)max_items;
	start = (s->hit_head >= s->hit_count) ?
		(s->hit_head - s->hit_count) : 0;
	if (s->hit_count >= TWT_BP_HITS)
		start = s->hit_head - TWT_BP_HITS;
	for (i = 0; i < count; i++)
		tmp[i] = s->hits[(start + i) % TWT_BP_HITS];
	spin_unlock_irqrestore(&s->lock, flags);
	mutex_unlock(&twt_bp.lock);

	a.items_copied = count;
	if (count && copy_to_user((void __user *)(uintptr_t)a.user_buffer_ptr,
				  tmp, sizeof(*tmp) * count))
		ret = -EFAULT;
	vfree(tmp);

	if (copy_to_user((void __user *)arg, &a, sizeof(a)))
		ret = -EFAULT;
	return ret;
}

long twt_bp_ioctl(unsigned int nr, unsigned long arg)
{
	switch (nr) {
	case TWT_NR_BP_INIT:
		if (twt_bp.inited)
			return -EALREADY;
		twt_bp.inited = true;
		return 0;
	case TWT_NR_BP_CHECK_INITED:
		return twt_bp.inited ? 0 : -EAGAIN;
	case TWT_NR_BP_GET_NUM_BRPS:
		return 1 + (int)((twt_read_id_aa64dfr0() >> 12) & 0xF);
	case TWT_NR_BP_GET_NUM_WRPS:
		return 1 + (int)((twt_read_id_aa64dfr0() >> 20) & 0xF);
	case TWT_NR_BP_INST:
		return twt_bp_inst(arg);
	case TWT_NR_BP_UNINST:
		return twt_bp_uninst(arg);
	case TWT_NR_BP_SUSPEND:
		return twt_bp_set_enabled(arg, false);
	case TWT_NR_BP_RESUME:
		return twt_bp_set_enabled(arg, true);
	case TWT_NR_BP_GET_HIT_COUNT:
		return twt_bp_get_hit_count(arg);
	case TWT_NR_BP_MODIFY:
		return twt_bp_modify(arg);
	case TWT_NR_BP_GET_HIT_ITEMS:
		return twt_bp_get_hit_items(arg);
	default:
		return -ENOTTY;
	}
}

int twt_bp_module_init(void)
{
	return 0;
}

void twt_bp_module_exit(void)
{
	int i;

	mutex_lock(&twt_bp.lock);
	for (i = 0; i < TWT_BP_MAX; i++) {
		struct twt_bp_slot *s = &twt_bp.slots[i];

		if (!s->used)
			continue;
		if (s->event)
			unregister_hw_breakpoint(s->event);
		s->event = NULL;
		if (s->task)
			put_task_struct(s->task);
		s->task = NULL;
		vfree(s->hits);
		s->hits = NULL;
		s->used = false;
	}
	mutex_unlock(&twt_bp.lock);
}
