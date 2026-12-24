// SPDX-License-Identifier: GPL-2.0
/*
 * paradise_ipi.c - cross-CPU register access and periodic sampling.
 *
 * User registers: an IPI is sent to the CPU that owns the target thread.
 * The service routine runs with that thread as "current" and looks at the
 * pt_regs frame the exception entry saved at the top of the kernel stack.
 * When the interrupted context is EL0, that frame is exactly what the
 * return path restores, so reads see the live user registers and writes
 * (X0..X30 and PC) take effect when the thread resumes.
 *
 * Threads that are not on a CPU fall back to thread.cpu_context (which
 * only holds the callee-saved half: X19..X29, SP and PC).
 *
 * FP/SIMD: when the target runs in user mode the hardware registers hold
 * its state (the kernel is built with -mgeneral-regs-only and only touches
 * them inside kernel_neon_begin), so Q0..Q31, FPSR and FPCR are read and
 * written directly from the IPI handler. A sleeping thread exposes the
 * copy in thread.fpsimd_state.
 *
 * Periodic sampling: a hrtimer arms up to four asynchronous IPI slots and
 * drains finished snapshots into a ring buffer.
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/sched/task.h>
#include <linux/sched/signal.h>
#include <linux/smp.h>
#include <linux/ktime.h>
#include <linux/hrtimer.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include <linux/uaccess.h>
#include <linux/random.h>
#include <linux/spinlock.h>
#include <linux/atomic.h>
#include <linux/pid.h>
#include <linux/errno.h>

#include <asm/ptrace.h>
#include <asm/processor.h>
#include <asm/memory.h>

#include "paradise_drv.h"

#define PDR_IPI_DEFAULT_US	8333
#define PDR_IPI_MAX_SLOTS	4
#define PDR_IPI_MIN_US		100
#define PDR_IPI_MAX_US		1000000

enum {
	PDR_OP_READ_REGS = 1,
	PDR_OP_READ_FP,
	PDR_OP_WRITE_REG,
	PDR_OP_WRITE_Q,
	PDR_OP_WRITE_PC,
};

struct pdr_ipi_req {
	struct task_struct	*task;
	int			op;
	int			reg;
	u64			value;
	u8			qbuf[16];
	struct pdr_ipi_regs	*regs;
	struct pdr_ipi_fp_regs	*fp;
	bool			ok;
};

/* ------------------------------------------------------------------ */
/* FP/SIMD helpers                                                     */
/* ------------------------------------------------------------------ */
static void pdr_save_vregs(u8 *dst)
{
	asm volatile(
		"str q0,  [%0, #0]\n"
		"str q1,  [%0, #16]\n"
		"str q2,  [%0, #32]\n"
		"str q3,  [%0, #48]\n"
		"str q4,  [%0, #64]\n"
		"str q5,  [%0, #80]\n"
		"str q6,  [%0, #96]\n"
		"str q7,  [%0, #112]\n"
		"str q8,  [%0, #128]\n"
		"str q9,  [%0, #144]\n"
		"str q10, [%0, #160]\n"
		"str q11, [%0, #176]\n"
		"str q12, [%0, #192]\n"
		"str q13, [%0, #208]\n"
		"str q14, [%0, #224]\n"
		"str q15, [%0, #240]\n"
		"str q16, [%0, #256]\n"
		"str q17, [%0, #272]\n"
		"str q18, [%0, #288]\n"
		"str q19, [%0, #304]\n"
		"str q20, [%0, #320]\n"
		"str q21, [%0, #336]\n"
		"str q22, [%0, #352]\n"
		"str q23, [%0, #368]\n"
		"str q24, [%0, #384]\n"
		"str q25, [%0, #400]\n"
		"str q26, [%0, #416]\n"
		"str q27, [%0, #432]\n"
		"str q28, [%0, #448]\n"
		"str q29, [%0, #464]\n"
		"str q30, [%0, #480]\n"
		"str q31, [%0, #496]\n"
		:
		: "r"(dst)
		: "memory");
}

static void pdr_load_q_one(u32 idx, const u8 *src)
{
	switch (idx) {
	case 0:  asm volatile("ldr q0,  [%0]" :: "r"(src) : "memory"); break;
	case 1:  asm volatile("ldr q1,  [%0]" :: "r"(src) : "memory"); break;
	case 2:  asm volatile("ldr q2,  [%0]" :: "r"(src) : "memory"); break;
	case 3:  asm volatile("ldr q3,  [%0]" :: "r"(src) : "memory"); break;
	case 4:  asm volatile("ldr q4,  [%0]" :: "r"(src) : "memory"); break;
	case 5:  asm volatile("ldr q5,  [%0]" :: "r"(src) : "memory"); break;
	case 6:  asm volatile("ldr q6,  [%0]" :: "r"(src) : "memory"); break;
	case 7:  asm volatile("ldr q7,  [%0]" :: "r"(src) : "memory"); break;
	case 8:  asm volatile("ldr q8,  [%0]" :: "r"(src) : "memory"); break;
	case 9:  asm volatile("ldr q9,  [%0]" :: "r"(src) : "memory"); break;
	case 10: asm volatile("ldr q10, [%0]" :: "r"(src) : "memory"); break;
	case 11: asm volatile("ldr q11, [%0]" :: "r"(src) : "memory"); break;
	case 12: asm volatile("ldr q12, [%0]" :: "r"(src) : "memory"); break;
	case 13: asm volatile("ldr q13, [%0]" :: "r"(src) : "memory"); break;
	case 14: asm volatile("ldr q14, [%0]" :: "r"(src) : "memory"); break;
	case 15: asm volatile("ldr q15, [%0]" :: "r"(src) : "memory"); break;
	case 16: asm volatile("ldr q16, [%0]" :: "r"(src) : "memory"); break;
	case 17: asm volatile("ldr q17, [%0]" :: "r"(src) : "memory"); break;
	case 18: asm volatile("ldr q18, [%0]" :: "r"(src) : "memory"); break;
	case 19: asm volatile("ldr q19, [%0]" :: "r"(src) : "memory"); break;
	case 20: asm volatile("ldr q20, [%0]" :: "r"(src) : "memory"); break;
	case 21: asm volatile("ldr q21, [%0]" :: "r"(src) : "memory"); break;
	case 22: asm volatile("ldr q22, [%0]" :: "r"(src) : "memory"); break;
	case 23: asm volatile("ldr q23, [%0]" :: "r"(src) : "memory"); break;
	case 24: asm volatile("ldr q24, [%0]" :: "r"(src) : "memory"); break;
	case 25: asm volatile("ldr q25, [%0]" :: "r"(src) : "memory"); break;
	case 26: asm volatile("ldr q26, [%0]" :: "r"(src) : "memory"); break;
	case 27: asm volatile("ldr q27, [%0]" :: "r"(src) : "memory"); break;
	case 28: asm volatile("ldr q28, [%0]" :: "r"(src) : "memory"); break;
	case 29: asm volatile("ldr q29, [%0]" :: "r"(src) : "memory"); break;
	case 30: asm volatile("ldr q30, [%0]" :: "r"(src) : "memory"); break;
	case 31: asm volatile("ldr q31, [%0]" :: "r"(src) : "memory"); break;
	default: break;
	}
}

static void pdr_read_fpcr(u32 *fpsr, u32 *fpcr)
{
	u64 a, b;

	asm volatile("mrs %0, fpsr" : "=r"(a));
	asm volatile("mrs %0, fpcr" : "=r"(b));
	*fpsr = (u32)a;
	*fpcr = (u32)b;
}

/* ------------------------------------------------------------------ */
/* register frame helpers                                              */
/* ------------------------------------------------------------------ */
static void pdr_fill_from_ptregs(struct pdr_ipi_regs *out, struct pt_regs *pt)
{
	int i;

	memset(out, 0, sizeof(*out));
	for (i = 0; i < 31; i++)
		out->x[i] = pt->regs[i];
	out->sp = pt->sp;
	out->pc = pt->pc;
	out->pstate = pt->pstate;
	out->valid = 1;
	out->is_user = 1;
}

static bool pdr_fill_from_thread(struct task_struct *t,
				 struct pdr_ipi_regs *out)
{
	struct cpu_context *cc = &t->thread.cpu_context;
	int i;

	if (cc->pc >= (unsigned long)TASK_SIZE_64)
		return false;

	memset(out, 0, sizeof(*out));

	/* copy what cpu_context actually holds: X19..X28, fp, sp, pc */
	out->x[19] = cc->x19;
	out->x[20] = cc->x20;
	out->x[21] = cc->x21;
	out->x[22] = cc->x22;
	out->x[23] = cc->x23;
	out->x[24] = cc->x24;
	out->x[25] = cc->x25;
	out->x[26] = cc->x26;
	out->x[27] = cc->x27;
	out->x[28] = cc->x28;
	out->x[29] = cc->fp;
	out->x[30] = 0;
	out->sp = cc->sp;
	out->pc = cc->pc;
	out->pstate = 0;
	out->valid = 1;
	out->is_user = 1;
	return true;
}

/* ------------------------------------------------------------------ */
/* IPI service routine                                                 */
/* ------------------------------------------------------------------ */
static void pdr_ipi_cb(void *info)
{
	struct pdr_ipi_req *r = info;
	struct pt_regs *pt;

	if (r->task != current)
		return;

	pt = task_pt_regs(current);
	if (!user_mode(pt))
		return;

	switch (r->op) {
	case PDR_OP_READ_REGS:
		pdr_fill_from_ptregs(r->regs, pt);
		r->ok = true;
		break;
	case PDR_OP_READ_FP:
		pdr_fill_from_ptregs(&r->fp->gp, pt);
		pdr_save_vregs((u8 *)r->fp->q);
		pdr_read_fpcr(&r->fp->fpsr, &r->fp->fpcr);
		r->fp->timestamp_ns = ktime_get_ns();
		r->fp->valid = 1;
		r->fp->fp_source = 1;	/* PARADISE_IPI_FP_SOURCE_HARDWARE */
		r->ok = true;
		break;
	case PDR_OP_WRITE_REG:
		if (r->reg >= 0 && r->reg < 31) {
			pt->regs[r->reg] = r->value;
			r->ok = true;
		}
		break;
	case PDR_OP_WRITE_PC:
		pt->pc = r->value;
		r->ok = true;
		break;
	case PDR_OP_WRITE_Q:
		if (r->reg >= 0 && r->reg < 32) {
			pdr_load_q_one((u32)r->reg, r->qbuf);
			r->ok = true;
		}
		break;
	default:
		break;
	}
}

/* ------------------------------------------------------------------ */
/* synchronous request                                                 */
/* ------------------------------------------------------------------ */
static int pdr_ipi_sync(struct task_struct *t, struct pdr_ipi_req *r)
{
	int cpu;

	r->task = t;
	r->ok = false;

	if (!t->on_cpu)
		return -EAGAIN;

	cpu = task_cpu(t);
	if (cpu == raw_smp_processor_id()) {
		if (t == current)
			pdr_ipi_cb(r);
	} else {
		if (smp_call_function_single(cpu, pdr_ipi_cb, r, 1))
			return -EAGAIN;
	}

	return r->ok ? 0 : -EAGAIN;
}

/* ------------------------------------------------------------------ */
/* public: register access                                             */
/* ------------------------------------------------------------------ */
int pdr_ipi_read_regs(s32 tid, u64 out)
{
	struct task_struct *t;
	struct pdr_ipi_req r;
	struct pdr_ipi_regs regs;
	int ret;

	if (tid <= 0 || !out)
		return -EINVAL;

	t = pdr_get_task(tid);
	if (!t)
		return -ESRCH;

	memset(&r, 0, sizeof(r));
	memset(&regs, 0, sizeof(regs));
	r.op = PDR_OP_READ_REGS;
	r.regs = &regs;

	ret = pdr_ipi_sync(t, &r);
	if (ret && !t->on_cpu) {
		if (!pdr_fill_from_thread(t, &regs))
			ret = -EAGAIN;
		else
			ret = 0;
	}

	put_task_struct(t);

	if (ret)
		return ret;

	if (copy_to_user((void __user *)(uintptr_t)out, &regs, sizeof(regs)))
		return -EFAULT;

	return 0;
}

int pdr_ipi_read_fp(s32 tid, u64 out)
{
	struct task_struct *t;
	struct pdr_ipi_req r;
	struct pdr_ipi_fp_regs *fp;
	int ret = -EAGAIN;

	if (tid <= 0 || !out)
		return -EINVAL;

	fp = kzalloc(sizeof(*fp), GFP_KERNEL);
	if (!fp)
		return -ENOMEM;

	t = pdr_get_task(tid);
	if (!t) {
		kfree(fp);
		return -ESRCH;
	}

	memset(&r, 0, sizeof(r));
	r.op = PDR_OP_READ_FP;
	r.fp = fp;

	ret = pdr_ipi_sync(t, &r);

	if (ret && !t->on_cpu) {
		struct fpsimd_state *st = &t->thread.fpsimd_state;

		if (!pdr_fill_from_thread(t, &fp->gp)) {
			ret = -EAGAIN;
		} else {
			memcpy(fp->q, st->user_fpsimd.vregs, sizeof(fp->q));
			fp->fpsr = st->user_fpsimd.fpsr;
			fp->fpcr = st->user_fpsimd.fpcr;
			fp->timestamp_ns = ktime_get_ns();
			fp->valid = 1;
			fp->fp_source = 0;	/* ...FROM_MEMORY */
			ret = 0;
		}
	}

	put_task_struct(t);

	if (ret) {
		kfree(fp);
		return ret;
	}

	if (copy_to_user((void __user *)(uintptr_t)out, fp, sizeof(*fp))) {
		kfree(fp);
		return -EFAULT;
	}

	kfree(fp);
	return 0;
}

int pdr_ipi_write_reg(s32 tid, u32 idx, u64 value)
{
	struct task_struct *t;
	struct pdr_ipi_req r;
	int ret;

	if (tid <= 0 || idx > 30)
		return -EINVAL;

	t = pdr_get_task(tid);
	if (!t)
		return -ESRCH;

	memset(&r, 0, sizeof(r));
	r.op = PDR_OP_WRITE_REG;
	r.reg = (int)idx;
	r.value = value;

	ret = pdr_ipi_sync(t, &r);
	put_task_struct(t);
	return ret;
}

int pdr_ipi_write_pc(s32 tid, u64 pc)
{
	struct task_struct *t;
	struct pdr_ipi_req r;
	int ret;

	if (tid <= 0 || (pc & 3) || pc >= (u64)TASK_SIZE_64)
		return -EINVAL;

	t = pdr_get_task(tid);
	if (!t)
		return -ESRCH;

	memset(&r, 0, sizeof(r));
	r.op = PDR_OP_WRITE_PC;
	r.value = pc;

	ret = pdr_ipi_sync(t, &r);
	put_task_struct(t);
	return ret;
}

int pdr_ipi_write_qreg(s32 tid, u32 idx, u64 uptr)
{
	struct task_struct *t;
	struct pdr_ipi_req r;
	int ret;

	if (tid <= 0 || idx > 31)
		return -EINVAL;

	memset(&r, 0, sizeof(r));
	if (copy_from_user(r.qbuf, (void __user *)(uintptr_t)uptr,
			   sizeof(r.qbuf)))
		return -EFAULT;

	t = pdr_get_task(tid);
	if (!t)
		return -ESRCH;

	r.op = PDR_OP_WRITE_Q;
	r.reg = (int)idx;

	ret = pdr_ipi_sync(t, &r);
	put_task_struct(t);
	return ret;
}

/* ------------------------------------------------------------------ */
/* periodic sampling                                                   */
/* ------------------------------------------------------------------ */
struct pdr_sample_slot {
	call_single_data_t	csd;
	atomic_t		state;		/* 0 free, 1 armed, 2 done */
	struct pdr_ipi_regs	regs;
	struct task_struct	*task;
	bool			ok;
};

struct pdr_sampler {
	spinlock_t		lock;
	struct hrtimer		timer;
	bool			running;
	struct task_struct	*task;		/* reference held while sampling */
	pid_t			tid;
	u32			interval_us;
	u32			jitter_pct;
	u32			capacity;
	struct pdr_ipi_regs	*ring;		/* capacity entries */
	u32			head;		/* next write index */
	u32			count;		/* buffered frames */
	u64			attempts;
	u64			valid;
	u64			not_running;
	u64			invalid;
	u64			send_errors;
	u64			coalesced;
	u64			overwritten;
	u64			reported_dropped;
	struct pdr_sample_slot	slots[PDR_IPI_MAX_SLOTS];
};

static struct pdr_sampler pdr_sampler;

static void pdr_sample_ipi_cb(void *info)
{
	struct pdr_sample_slot *slot = info;
	struct pdr_ipi_req r;
	struct pt_regs *pt;

	slot->ok = false;

	if (!slot->task || slot->task != current)
		goto out;

	pt = task_pt_regs(current);
	if (!user_mode(pt))
		goto out;

	memset(&r, 0, sizeof(r));
	r.task = current;
	r.op = PDR_OP_READ_REGS;
	r.regs = &slot->regs;
	pdr_ipi_cb(&r);
	slot->ok = r.ok;

out:
	atomic_set(&slot->state, 2);
}

static void pdr_sample_push(struct pdr_sampler *s,
			    const struct pdr_ipi_regs *regs)
{
	if (s->count >= s->capacity) {
		/* buffer full: drop the oldest frame */
		s->head = (s->head + 1) % s->capacity;
		s->count--;
		s->overwritten++;
	}

	s->ring[s->head] = *regs;
	s->head = (s->head + 1) % s->capacity;
	s->count++;
}

static enum hrtimer_restart pdr_sample_timer(struct hrtimer *timer)
{
	struct pdr_sampler *s = container_of(timer, struct pdr_sampler, timer);
	struct task_struct *t;
	unsigned long flags;
	u64 ns;
	int i;

	spin_lock_irqsave(&s->lock, flags);

	for (i = 0; i < PDR_IPI_MAX_SLOTS; i++) {
		struct pdr_sample_slot *slot = &s->slots[i];

		if (atomic_read(&slot->state) != 2)
			continue;

		if (slot->ok) {
			pdr_sample_push(s, &slot->regs);
			s->valid++;
		} else {
			s->invalid++;
		}
		slot->task = NULL;
		atomic_set(&slot->state, 0);
	}

	if (!s->running || !s->task) {
		spin_unlock_irqrestore(&s->lock, flags);
		return HRTIMER_NORESTART;
	}

	/* re-arm the timer with the configured (possibly jittered) interval */
	ns = (u64)s->interval_us * 1000ull;
	if (s->jitter_pct) {
		u64 span = ns * s->jitter_pct / 100ull;
		u32 rnd = prandom_u32();

		if (span)
			ns = ns - span + (rnd % (2 * span + 1));
	}
	hrtimer_forward_now(timer, ns_to_ktime(ns));

	/* arm one more snapshot if a slot is free */
	t = s->task;

	if (!t->on_cpu) {
		s->not_running++;
		goto out;
	}

	for (i = 0; i < PDR_IPI_MAX_SLOTS; i++) {
		struct pdr_sample_slot *slot = &s->slots[i];
		int cpu;

		if (atomic_read(&slot->state) != 0)
			continue;

		slot->task = t;
		slot->ok = false;
		atomic_set(&slot->state, 1);

		slot->csd.func = pdr_sample_ipi_cb;
		slot->csd.info = slot;
		slot->csd.flags = 0;

		cpu = task_cpu(t);
		s->attempts++;
		if (smp_call_function_single_async(cpu, &slot->csd)) {
			s->send_errors++;
			atomic_set(&slot->state, 0);
			slot->task = NULL;
		}
		goto out;
	}

	/* no free slot */
	s->coalesced++;

out:
	spin_unlock_irqrestore(&s->lock, flags);
	return HRTIMER_RESTART;
}

int pdr_ipi_sample_start(struct pdr_ipi_sample_start *req)
{
	struct task_struct *t;
	unsigned long flags;
	u32 cap, interval, jitter;

	if (req->tid <= 0)
		return -EINVAL;

	interval = req->interval_us ? req->interval_us : PDR_IPI_DEFAULT_US;
	if (interval < PDR_IPI_MIN_US || interval > PDR_IPI_MAX_US)
		return -EINVAL;
	if (req->jitter_pct > 50)
		return -EINVAL;

	cap = req->max_samples ? req->max_samples : 256;
	if (cap > PARADISE_IPI_SAMPLE_MAX_CAPACITY)
		return -EINVAL;

	t = pdr_get_task(req->tid);
	if (!t)
		return -ESRCH;

	pdr_ipi_sample_stop();

	spin_lock_irqsave(&pdr_sampler.lock, flags);
	pdr_sampler.ring = vmalloc(cap * sizeof(struct pdr_ipi_regs));
	if (!pdr_sampler.ring) {
		spin_unlock_irqrestore(&pdr_sampler.lock, flags);
		put_task_struct(t);
		return -ENOMEM;
	}
	pdr_sampler.capacity = cap;
	pdr_sampler.head = 0;
	pdr_sampler.count = 0;
	pdr_sampler.task = t;
	pdr_sampler.tid = req->tid;
	pdr_sampler.interval_us = interval;
	pdr_sampler.jitter_pct = req->jitter_pct;
	pdr_sampler.attempts = 0;
	pdr_sampler.valid = 0;
	pdr_sampler.not_running = 0;
	pdr_sampler.invalid = 0;
	pdr_sampler.send_errors = 0;
	pdr_sampler.coalesced = 0;
	pdr_sampler.overwritten = 0;
	pdr_sampler.reported_dropped = 0;
	pdr_sampler.running = true;
	spin_unlock_irqrestore(&pdr_sampler.lock, flags);

	hrtimer_init(&pdr_sampler.timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	pdr_sampler.timer.function = pdr_sample_timer;
	hrtimer_start(&pdr_sampler.timer,
		      ns_to_ktime((u64)interval * 1000ull), HRTIMER_MODE_REL);

	return 0;
}

int pdr_ipi_sample_stop(void)
{
	unsigned long flags;
	void *ring;

	if (!pdr_sampler.running && !pdr_sampler.ring)
		return 0;

	hrtimer_cancel(&pdr_sampler.timer);

	spin_lock_irqsave(&pdr_sampler.lock, flags);
	pdr_sampler.running = false;
	ring = pdr_sampler.ring;
	pdr_sampler.ring = NULL;
	pdr_sampler.count = 0;
	pdr_sampler.head = 0;
	pdr_sampler.capacity = 0;
	pdr_sampler.tid = 0;
	spin_unlock_irqrestore(&pdr_sampler.lock, flags);

	vfree(ring);
	return 0;
}

int pdr_ipi_sample_fetch(struct pdr_ipi_sample_fetch *req)
{
	unsigned long flags;
	u32 cap = req->capacity;
	u32 n, first, i;
	struct pdr_ipi_regs *tmp;
	int ret = 0;

	if (cap == 0 || cap > PARADISE_IPI_SAMPLE_MAX_CAPACITY || !req->out)
		return -EINVAL;

	tmp = vmalloc(cap * sizeof(*tmp));
	if (!tmp)
		return -ENOMEM;

	spin_lock_irqsave(&pdr_sampler.lock, flags);
	if (!pdr_sampler.ring || !pdr_sampler.capacity) {
		spin_unlock_irqrestore(&pdr_sampler.lock, flags);
		vfree(tmp);
		return -EINVAL;
	}

	n = min(cap, pdr_sampler.count);
	first = (pdr_sampler.head + pdr_sampler.capacity - pdr_sampler.count)
		% pdr_sampler.capacity;

	for (i = 0; i < n; i++)
		tmp[i] = pdr_sampler.ring[(first + i) % pdr_sampler.capacity];

	pdr_sampler.count -= n;
	req->dropped = (u32)(pdr_sampler.overwritten -
			     pdr_sampler.reported_dropped);
	pdr_sampler.reported_dropped = pdr_sampler.overwritten;
	spin_unlock_irqrestore(&pdr_sampler.lock, flags);

	if (n && copy_to_user((void __user *)(uintptr_t)req->out, tmp,
			      n * sizeof(*tmp)))
		ret = -EFAULT;

	vfree(tmp);

	req->fetched = n;
	req->ok = ret == 0 ? 1 : 0;
	return ret;
}

int pdr_ipi_sample_stats(u64 out)
{
	struct pdr_ipi_sampler_stats st;
	unsigned long flags;

	memset(&st, 0, sizeof(st));

	spin_lock_irqsave(&pdr_sampler.lock, flags);
	st.attempts = pdr_sampler.attempts;
	st.valid = pdr_sampler.valid;
	st.not_running = pdr_sampler.not_running;
	st.invalid = pdr_sampler.invalid;
	st.send_errors = pdr_sampler.send_errors;
	st.coalesced = pdr_sampler.coalesced;
	st.overwritten = pdr_sampler.overwritten;
	st.tid = pdr_sampler.running ? (u32)pdr_sampler.tid : 0;
	st.running = pdr_sampler.running ? 1 : 0;
	st.capacity = pdr_sampler.capacity;
	st.buffered = pdr_sampler.count;
	spin_unlock_irqrestore(&pdr_sampler.lock, flags);

	if (copy_to_user((void __user *)(uintptr_t)out, &st, sizeof(st)))
		return -EFAULT;

	return 0;
}

void pdr_ipi_exit(void)
{
	pdr_ipi_sample_stop();
}
