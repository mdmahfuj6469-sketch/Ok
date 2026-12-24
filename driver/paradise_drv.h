/* SPDX-License-Identifier: GPL-2.0 */
/* Internal interfaces shared between the paradise module components. */
#ifndef _PARADISE_DRV_H
#define _PARADISE_DRV_H

#include <linux/types.h>
#include <linux/uaccess.h>
#include "paradise_abi.h"

/* ---- process helpers (paradise_mem.c) ---- */
struct task_struct *pdr_get_task(s32 pid);
struct mm_struct *pdr_get_mm(s32 pid);

int pdr_read(s32 pid, u64 addr, u64 ubuf, u64 size);
int pdr_write(s32 pid, u64 addr, u64 ubuf, u64 size);
int pdr_read_batch(struct pdr_batch_read *req);
int pdr_find_pid(u64 uname, s32 *out_pid);
int pdr_is_alive(s32 pid, s32 *alive);
int pdr_list_procs(u64 bitmap, u64 bitmap_size, u64 count_out);
int pdr_module_base(s32 pid, u64 uname, u64 *out);
int pdr_get_tls(s32 tid, u32 main_of, u64 *out);

/* ---- touch (paradise_touch.c) ---- */
int pdr_touch_probe(void);
int pdr_touch_init(s32 sx, s32 sy, u32 backend);
int pdr_touch_point(u32 op, s32 slot, s32 x, s32 y);
int pdr_touch_raw(u32 cmd, u32 x, u32 y, u32 mask);
void pdr_touch_exit(void);

/* ---- breakpoints (paradise_bp.c) ---- */
int pdr_bp_set(u32 kind, struct pdr_bp_set *req);
int pdr_bp_remove(u32 kind, struct pdr_bp_clear *req);
int pdr_bp_get_config(u32 kind, struct pdr_bp_get_config *req);
int pdr_bp_get_records(u32 kind, struct pdr_bp_records *req);
int pdr_bp_set_record(u32 kind, struct pdr_bp_set_record *req);
int pdr_bp_clear_records(u32 kind, struct pdr_bp_clear *req);

/* ---- ipi (paradise_ipi.c) ---- */
int pdr_ipi_read_regs(s32 tid, u64 out);
int pdr_ipi_read_fp(s32 tid, u64 out);
int pdr_ipi_write_reg(s32 tid, u32 idx, u64 value);
int pdr_ipi_write_qreg(s32 tid, u32 idx, u64 value);
int pdr_ipi_write_pc(s32 tid, u64 pc);
int pdr_ipi_sample_start(struct pdr_ipi_sample_start *req);
int pdr_ipi_sample_stop(void);
int pdr_ipi_sample_fetch(struct pdr_ipi_sample_fetch *req);
int pdr_ipi_sample_stats(u64 out);
void pdr_ipi_exit(void);

/* ---- reported by the module ---- */
u32 pdr_features(void);
void pdr_node_name(char *buf, unsigned int len);

#endif /* _PARADISE_DRV_H */
