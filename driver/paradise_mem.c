// SPDX-License-Identifier: GPL-2.0
/*
 * paradise_mem.c - process memory, pid and module helpers.
 *
 * Everything here is hook free: the target process is never modified, no
 * syscall is patched and no kallsyms lookup is performed. Addresses are
 * translated through the target mm's own page tables (and, when a page
 * simply is not resident yet, faulted in through access_process_vm()).
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/sched/mm.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/pid.h>
#include <linux/mm.h>
#include <linux/mm_types.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/fs.h>
#include <linux/dcache.h>
#include <linux/string.h>
#include <linux/cred.h>
#include <linux/highmem.h>

#include <asm/pgtable.h>
#include <asm/page.h>
#include <asm/memory.h>

#include "paradise_drv.h"

#define PDR_NAME_MAX	256
#define PDR_PATH_MAX	1024

/* ------------------------------------------------------------------ */
/* task / mm helpers                                                   */
/* ------------------------------------------------------------------ */
struct task_struct *pdr_get_task(s32 pid)
{
	struct pid *p;
	struct task_struct *t;

	if (pid <= 0)
		return NULL;

	rcu_read_lock();
	p = find_vpid(pid);
	t = p ? pid_task(p, PIDTYPE_PID) : NULL;
	if (t)
		get_task_struct(t);
	rcu_read_unlock();

	return t;
}

struct mm_struct *pdr_get_mm(s32 pid)
{
	struct task_struct *t;
	struct mm_struct *mm;

	t = pdr_get_task(pid);
	if (!t)
		return NULL;

	mm = get_task_mm(t);
	put_task_struct(t);

	return mm;
}

/* ------------------------------------------------------------------ */
/* page table translation                                              */
/* ------------------------------------------------------------------ */
static int pdr_translate(struct mm_struct *mm, unsigned long va,
			 phys_addr_t *pa)
{
	pgd_t *pgd;
	pud_t *pud;
	pmd_t *pmd;
	pte_t *pte;
	unsigned long pfn;

	pgd = pgd_offset(mm, va);
	if (!pgd || pgd_none(*pgd) || pgd_bad(*pgd))
		return -EFAULT;

	pud = pud_offset(pgd, va);
	if (!pud || pud_none(*pud) || pud_bad(*pud))
		return -EFAULT;

	pmd = pmd_offset(pud, va);
	if (!pmd || pmd_none(*pmd))
		return -EFAULT;

	if (pmd_sect(*pmd)) {
		phys_addr_t base;

		base = (phys_addr_t)(pmd_val(*pmd) & PHYS_MASK);
		base &= ~(phys_addr_t)(PMD_SIZE - 1);
		if (!pfn_valid(__phys_to_pfn(base)))
			return -EFAULT;
		*pa = base | (phys_addr_t)(va & (PMD_SIZE - 1));
		return 0;
	}

	pte = pte_offset_map(pmd, va);
	if (!pte)
		return -EFAULT;

	if (pte_none(*pte) || !pte_present(*pte)) {
		pte_unmap(pte);
		return -EFAULT;
	}

	pfn = pte_pfn(*pte);
	pte_unmap(pte);

	if (!pfn_valid(pfn))
		return -EFAULT;

	*pa = PFN_PHYS(pfn) | (phys_addr_t)(va & ~PAGE_MASK);
	return 0;
}

/*
 * Copy @size bytes between the caller's buffer and the target process.
 * Walks the target page tables first; pages that are not resident take the
 * access_process_vm() path so they get faulted in the normal way.
 */
static int pdr_xfer(s32 pid, u64 addr, u64 ubuf, u64 size, bool to_user)
{
	struct mm_struct *mm;
	u64 done = 0;

	if (!size || !ubuf)
		return -EINVAL;

	mm = pdr_get_mm(pid);
	if (!mm)
		return -ESRCH;

	while (done < size) {
		unsigned long cur = (unsigned long)(addr + done);
		size_t off = cur & ~PAGE_MASK;
		u64 n = size - done;
		phys_addr_t pa;
		void *kaddr;
		int err;

		if (n > (u64)(PAGE_SIZE - off))
			n = PAGE_SIZE - off;

		down_read(&mm->mmap_sem);
		err = pdr_translate(mm, cur, &pa);
		up_read(&mm->mmap_sem);

		if (err)
			break;

		kaddr = __va(pa & PAGE_MASK);

		if (to_user) {
			if (copy_to_user((char __user *)(uintptr_t)ubuf + done,
					 (char *)kaddr + off, n))
				break;
		} else {
			if (copy_from_user((char *)kaddr + off,
					   (const char __user *)(uintptr_t)ubuf + done,
					   n))
				break;
		}
		done += n;
	}

	mmput(mm);

	if (done < size) {
		struct task_struct *t;
		char *bounce;
		u64 left = size - done;
		u64 cur = addr + done;

		t = pdr_get_task(pid);
		if (!t)
			return -ESRCH;

		bounce = kmalloc(PAGE_SIZE, GFP_KERNEL);
		if (!bounce) {
			put_task_struct(t);
			return -ENOMEM;
		}

		while (left) {
			size_t n = min_t(size_t, left, PAGE_SIZE);
			int got;

			if (to_user) {
				got = access_process_vm(t, cur, bounce, n, FOLL_FORCE);
				if (got <= 0)
					break;
				if (copy_to_user((char __user *)(uintptr_t)ubuf + done,
						 bounce, got))
					break;
			} else {
				if (copy_from_user(bounce,
						   (const char __user *)(uintptr_t)ubuf + done,
						   n))
					break;
				got = access_process_vm(t, cur, bounce, n,
							FOLL_FORCE | FOLL_WRITE);
				if (got <= 0)
					break;
			}
			done += got;
			cur += got;
			left -= got;
		}

		kfree(bounce);
		put_task_struct(t);
	}

	return done == size ? 0 : -EIO;
}

int pdr_read(s32 pid, u64 addr, u64 ubuf, u64 size)
{
	if (size > (u64)(SZ_256M))
		return -EINVAL;
	return pdr_xfer(pid, addr, ubuf, size, true);
}

int pdr_write(s32 pid, u64 addr, u64 ubuf, u64 size)
{
	if (size > (u64)(SZ_256M))
		return -EINVAL;
	return pdr_xfer(pid, addr, ubuf, size, false);
}

int pdr_read_batch(struct pdr_batch_read *req)
{
	struct pdr_batch_item *items;
	u32 i;
	u64 off = 0, total = 0;
	int ret = 0;

	if (req->count == 0 || req->count > PARADISE_MAX_BATCH_READ)
		return -EINVAL;

	items = kmalloc_array(req->count, sizeof(*items), GFP_KERNEL);
	if (!items)
		return -ENOMEM;

	if (copy_from_user(items, (void __user *)(uintptr_t)req->items,
			   req->count * sizeof(*items))) {
		kfree(items);
		return -EFAULT;
	}

	for (i = 0; i < req->count; i++) {
		if (!items[i].size) {
			ret = -EINVAL;
			goto out;
		}
		total += items[i].size;
		if (total > PARADISE_BATCH_DATA_SIZE) {
			ret = -EINVAL;
			goto out;
		}
	}

	if (req->buf_size < total) {
		ret = -EINVAL;
		goto out;
	}

	for (i = 0; i < req->count; i++) {
		ret = pdr_xfer(req->pid, items[i].addr, req->buf + off,
			       items[i].size, true);
		if (ret)
			break;
		off += items[i].size;
	}

out:
	kfree(items);
	return ret;
}

/* ------------------------------------------------------------------ */
/* process list / lookup                                               */
/* ------------------------------------------------------------------ */
int pdr_find_pid(u64 uname, s32 *out_pid)
{
	char name[64];
	struct task_struct *p;
	int found = 0;

	if (copy_from_user(name, (void __user *)(uintptr_t)uname,
			   sizeof(name) - 1))
		return -EFAULT;
	name[sizeof(name) - 1] = '\0';
	if (!name[0])
		return -EINVAL;

	rcu_read_lock();
	for_each_process(p) {
		if (!p->mm)
			continue;
		if (strncmp(p->comm, name, sizeof(p->comm)))
			continue;
		found = pid_vnr(task_tgid(p));
		if (found)
			break;
	}
	rcu_read_unlock();

	*out_pid = found;
	return 0;
}

int pdr_is_alive(s32 pid, s32 *alive)
{
	struct task_struct *t;

	if (pid <= 0) {
		*alive = 0;
		return 0;
	}

	t = pdr_get_task(pid);
	if (t) {
		*alive = 1;
		put_task_struct(t);
	} else {
		*alive = 0;
	}
	return 0;
}

int pdr_list_procs(u64 bitmap, u64 bitmap_size, u64 count_out)
{
	u8 *bits;
	size_t bytes = 8192;
	struct task_struct *p;
	u32 count = 0;
	size_t count_sz = 0;

	if (bitmap_size < bytes)
		return -EINVAL;
	if (bitmap_size > (u64)(SZ_1M))
		bytes = bitmap_size;

	bits = kzalloc(bytes, GFP_KERNEL);
	if (!bits)
		return -ENOMEM;

	rcu_read_lock();
	for_each_process(p) {
		pid_t nr = pid_vnr(task_tgid(p));

		if (nr <= 0 || nr > 65535)
			continue;
		if (!p->mm)
			continue;
		set_bit(nr, (unsigned long *)bits);
		count++;
	}
	rcu_read_unlock();

	if (copy_to_user((void __user *)(uintptr_t)bitmap, bits, 8192)) {
		kfree(bits);
		return -EFAULT;
	}
	kfree(bits);

	count_sz = count;
	if (count_out &&
	    copy_to_user((void __user *)(uintptr_t)count_out, &count_sz,
			 sizeof(count_sz)))
		return -EFAULT;

	return 0;
}

/* ------------------------------------------------------------------ */
/* module base lookup                                                  */
/* ------------------------------------------------------------------ */
static bool pdr_name_match(const char *path, const char *want)
{
	size_t len = strlen(want);

	if (!strcmp(path, want))
		return true;
	if (strncmp(path, want, len))
		return false;
	return path[len] == '\0' || path[len] == ' ';
}

int pdr_module_base(s32 pid, u64 uname, u64 *out)
{
	struct mm_struct *mm;
	struct vm_area_struct *vma;
	char name[PDR_NAME_MAX];
	char *path;
	int ret = -ENOENT;

	memset(name, 0, sizeof(name));
	if (copy_from_user(name, (void __user *)(uintptr_t)uname,
			   sizeof(name) - 1))
		return -EFAULT;
	name[sizeof(name) - 1] = '\0';
	if (!name[0])
		return -EINVAL;

	mm = pdr_get_mm(pid);
	if (!mm)
		return -ESRCH;

	path = kmalloc(PDR_PATH_MAX, GFP_KERNEL);
	if (!path) {
		mmput(mm);
		return -ENOMEM;
	}

	down_read(&mm->mmap_sem);
	for (vma = mm->mmap; vma; vma = vma->vm_next) {
		char *p, *base;

		if (!vma->vm_file)
			continue;

		p = d_path(&vma->vm_file->f_path, path, PDR_PATH_MAX);
		if (IS_ERR_OR_NULL(p))
			continue;

		if (pdr_name_match(p, name)) {
			*out = vma->vm_start;
			ret = 0;
			break;
		}

		base = strrchr(p, '/');
		if (base && pdr_name_match(base + 1, name)) {
			*out = vma->vm_start;
			ret = 0;
			break;
		}
	}
	up_read(&mm->mmap_sem);

	kfree(path);
	mmput(mm);

	return ret;
}

/* ------------------------------------------------------------------ */
/* TPIDR_EL0                                                           */
/* ------------------------------------------------------------------ */
int pdr_get_tls(s32 tid, u32 main_of, u64 *out)
{
	struct task_struct *t;
	u64 val = 0;

	if (tid <= 0)
		return -EINVAL;

	t = pdr_get_task(tid);
	if (!t)
		return -ESRCH;

	if (main_of) {
		struct task_struct *leader = t->group_leader;

		if (leader) {
			get_task_struct(leader);
			put_task_struct(t);
			t = leader;
		}
	}

	val = t->thread.tp_value;
	put_task_struct(t);

	*out = val;
	return 0;
}
