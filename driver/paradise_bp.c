// SPDX-License-Identifier: GPL-2.0
/*
 * paradise_bp.c - hardware breakpoint interface.
 *
 * The hardware breakpoints are intentionally not implemented: the device
 * profile for this build asked for no HWBP support, only a no-op stub so the
 * ABI stays complete and the client never hits an unexpected error.
 *
 * Every entry point succeeds and leaves the caller's output structures
 * zeroed. PTEBP / CLONEBP / PTEBP_COORDS are answered with -EOPNOTSUPP by
 * the ioctl dispatcher, they are a different feature family.
 */
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/uaccess.h>

#include "paradise_drv.h"

static void pdr_bp_zero_user(u64 uptr, size_t len)
{
	if (!uptr)
		return;
	if (clear_user((void __user *)(uintptr_t)uptr, len))
		; /* a bad pointer just leaves the buffer untouched */
}

int pdr_bp_set(u32 kind, struct pdr_bp_set *req)
{
	(void)kind;
	(void)req;
	return 0;
}

int pdr_bp_remove(u32 kind, struct pdr_bp_clear *req)
{
	(void)kind;
	(void)req;
	return 0;
}

int pdr_bp_get_config(u32 kind, struct pdr_bp_get_config *req)
{
	(void)kind;
	if (req)
		pdr_bp_zero_user(req->config, sizeof(struct pdr_bp_config));
	return 0;
}

int pdr_bp_get_records(u32 kind, struct pdr_bp_records *req)
{
	(void)kind;
	if (!req)
		return 0;
	if (req->count_out)
		put_user(0, (u32 __user *)(uintptr_t)req->count_out);
	return 0;
}

int pdr_bp_set_record(u32 kind, struct pdr_bp_set_record *req)
{
	(void)kind;
	(void)req;
	return 0;
}

int pdr_bp_clear_records(u32 kind, struct pdr_bp_clear *req)
{
	(void)kind;
	(void)req;
	return 0;
}
