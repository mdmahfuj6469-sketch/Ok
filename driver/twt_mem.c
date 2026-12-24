// SPDX-License-Identifier: GPL-2.0
/*
 * Process / memory access ioctls.
 *
 * Memory read/write goes straight through access_process_vm() (page-table
 * walk + copy, no inline/syscall hooks) after taking a reference with
 * get_task_mm() and dropping it with mmput().
 */
#include "twt_internal.h"

#define TWT_MEM_CHUNK 4096

static bool twt_vma_name_match(struct vm_area_struct *vma, const char *name)
{
	struct file *file;
	const char *base;

	if (!vma->vm_file)
		return false;
	file = vma->vm_file;
	base = file->f_path.dentry->d_name.name;
	if (strcmp(base, name) == 0)
		return true;

	if (strchr(name, '/')) {
		char buf[256];
		char *p = d_path(&file->f_path, buf, sizeof(buf));

		if (!IS_ERR(p) && strcmp(p, name) == 0)
			return true;
	}
	return false;
}

static long twt_get_pid(unsigned long arg)
{
	struct twt_request req;
	char name[256];
	pid_t out = 0;
	int ret;

	if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
		return -EFAULT;
	if (copy_from_user(name, (void __user *)req.buffer, sizeof(name) - 1))
		return -EFAULT;
	name[sizeof(name) - 1] = '\0';

	ret = twt_find_task_by_name(name, &out);
	req.pid = (ret == 0) ? out : -1;
	if (copy_to_user((void __user *)arg, &req, sizeof(req)))
		return -EFAULT;
	return (ret == 0) ? 0 : -ESRCH;
}

static long twt_module_lookup(unsigned long arg, bool want_bss)
{
	struct twt_request req;
	struct task_struct *task;
	struct mm_struct *mm;
	struct vm_area_struct *vma;
	char name[256];
	unsigned long base = 0, top = 0;

	if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
		return -EFAULT;
	if (copy_from_user(name, (void __user *)req.buffer, sizeof(name) - 1))
		return -EFAULT;
	name[sizeof(name) - 1] = '\0';

	task = twt_find_task_by_pid(req.pid);
	if (!task)
		return -ESRCH;
	mm = get_task_mm(task);
	if (!mm) {
		put_task_struct(task);
		return -ESRCH;
	}

	down_read(&mm->mmap_sem);
	for (vma = mm->mmap; vma; vma = vma->vm_next) {
		if (!twt_vma_name_match(vma, name))
			continue;
		if (!base || vma->vm_start < base)
			base = vma->vm_start;
		if (vma->vm_end > top)
			top = vma->vm_end;
	}
	if (want_bss && top) {
		for (vma = mm->mmap; vma; vma = vma->vm_next) {
			if (vma->vm_start == top && !vma->vm_file)
				top = vma->vm_end;
		}
	}
	up_read(&mm->mmap_sem);

	mmput(mm);
	put_task_struct(task);

	req.addr = want_bss ? top : base;
	if (copy_to_user((void __user *)arg, &req, sizeof(req)))
		return -EFAULT;
	return (want_bss ? top : base) ? 0 : -ENOENT;
}

static long twt_access_mem(unsigned long arg, bool is_write)
{
	struct twt_request req;
	struct task_struct *task;
	struct mm_struct *mm;
	void *kbuf;
	size_t done = 0;
	int rc = 0;

	if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
		return -EFAULT;
	if (!req.size)
		return 0;

	task = twt_find_task_by_pid(req.pid);
	if (!task)
		return -ESRCH;
	mm = get_task_mm(task);
	if (!mm) {
		put_task_struct(task);
		return -ESRCH;
	}

	kbuf = kmalloc(TWT_MEM_CHUNK, GFP_KERNEL);
	if (!kbuf) {
		mmput(mm);
		put_task_struct(task);
		return -ENOMEM;
	}

	while (done < req.size) {
		size_t n = req.size - done;
		void __user *uptr = (void __user *)(uintptr_t)(req.buffer + done);
		int r;

		if (n > TWT_MEM_CHUNK)
			n = TWT_MEM_CHUNK;

		if (is_write) {
			if (copy_from_user(kbuf, uptr, n)) {
				rc = -EFAULT;
				break;
			}
			r = access_process_vm(task, (unsigned long)(req.addr + done),
					      kbuf, (int)n, FOLL_WRITE);
		} else {
			r = access_process_vm(task, (unsigned long)(req.addr + done),
					      kbuf, (int)n, 0);
			if (r > 0 && copy_to_user(uptr, kbuf, r)) {
				rc = -EFAULT;
				break;
			}
		}
		if (r <= 0) {
			rc = -EIO;
			break;
		}
		done += (size_t)r;
		if ((size_t)r < n)
			break;
	}

	kfree(kbuf);
	mmput(mm);
	put_task_struct(task);

	if (rc == 0 && done < req.size)
		rc = -EIO;
	return rc;
}

static long twt_get_thread_tls(unsigned long arg)
{
	struct twt_tls_request req;
	struct task_struct *task;
	int rc = 0;

	if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
		return -EFAULT;

	task = twt_find_task_by_pid(req.tid > 0 ? req.tid : req.pid);
	if (!task) {
		req.result = -ESRCH;
		req.tls_value = 0;
		rc = -ESRCH;
	} else {
		req.tls_value = task->thread.tp_value;
		req.result = 0;
		put_task_struct(task);
	}

	if (copy_to_user((void __user *)arg, &req, sizeof(req)))
		return -EFAULT;
	return rc;
}

static u64 twt_read_id_aa64isar0(void)
{
	u64 v;

	asm volatile("mrs %0, id_aa64isar0_el1" : "=r"(v));
	return v;
}

static long twt_exec_pacga(unsigned long arg)
{
	struct twt_pacga_request req;
	struct task_struct *task;
	u64 isar0 = twt_read_id_aa64isar0();
	u32 apa = (u32)((isar0 >> 4) & 0xF);

	if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
		return -EFAULT;

	req.ok = 0;
	req.result_pac = 0;

	if (apa == 0) {
		/* No ARMv8.3 generic auth on this CPU. */
		if (copy_to_user((void __user *)arg, &req, sizeof(req)))
			return -EFAULT;
		return 0;
	}

	task = twt_find_task_by_pid(req.pid);
	if (!task)
		return -ESRCH;
	put_task_struct(task);

	{
		register u64 x0 asm("x0") = req.value;
		register u64 x1 asm("x1") = req.modifier;

		/*
		 * pacga x0, x0, x1  (ARMv8.3 PACGA, opcode 0x9ac13000)
		 *
		 * Emitted as a raw .inst word: older clang (r383902) does not
		 * know the "pauth" asm extension name, and the inline asm text
		 * is re-assembled at ThinLTO link time without per-file -march.
		 */
		asm volatile(".inst 0x9ac13000" : "+r"(x0) : "r"(x1));
		req.result_pac = x0;
		req.ok = 1;
	}

	if (copy_to_user((void __user *)arg, &req, sizeof(req)))
		return -EFAULT;
	return 0;
}

long twt_mem_ioctl(unsigned int nr, unsigned long arg)
{
	switch (nr) {
	case TWT_NR_GET_PID:
		return twt_get_pid(arg);
	case TWT_NR_MODULE_BASE:
		return twt_module_lookup(arg, false);
	case TWT_NR_MODULE_BSS:
		return twt_module_lookup(arg, true);
	case TWT_NR_READ_MEM:
	case TWT_NR_READ_MEM_V2:
		return twt_access_mem(arg, false);
	case TWT_NR_WRITE_MEM:
		return twt_access_mem(arg, true);
	case TWT_NR_GET_THREAD_TLS:
		return twt_get_thread_tls(arg);
	case TWT_NR_EXEC_PACGA:
		return twt_exec_pacga(arg);
	default:
		return -ENOTTY;
	}
}
