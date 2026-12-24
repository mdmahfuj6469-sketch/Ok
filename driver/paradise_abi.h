/* SPDX-License-Identifier: GPL-2.0 */
/*
 * paradise_abi.h - kernel <-> userspace ioctl ABI for the Paradise driver.
 *
 * The struct layouts in here are the binary contract with libparadise.so.
 * Every structure that crosses the ioctl boundary mirrors the matching
 * userspace type from paradise_api.h byte for byte (same offsets, same
 * sizes), so the C++ API can be implemented as a thin wrapper.
 *
 * The header is shared: it compiles both inside the kernel and in a normal
 * userspace translation unit.
 */
#ifndef _PARADISE_ABI_H
#define _PARADISE_ABI_H

#if defined(__KERNEL__)
#include <linux/types.h>
#include <linux/ioctl.h>
typedef __u8  pdr_u8;
typedef __u16 pdr_u16;
typedef __u32 pdr_u32;
typedef __u64 pdr_u64;
typedef __s32 pdr_s32;
typedef __s64 pdr_s64;
typedef __uint128_t pdr_u128;
#else
#include <stdint.h>
#include <stddef.h>
#include <sys/ioctl.h>
typedef uint8_t  pdr_u8;
typedef uint16_t pdr_u16;
typedef uint32_t pdr_u32;
typedef uint64_t pdr_u64;
typedef int32_t  pdr_s32;
typedef int64_t  pdr_s64;
typedef unsigned __int128 pdr_u128;
#endif

#define PARADISE_IOC_MAGIC	'P'	/* 0x50 - only the kernel ABI uses this */

/* handshake */
#define PARADISE_ABI_MAGIC	0x50445256u	/* "PDRV" */
#define PARADISE_ABI_VERSION	0x00010000u

/* feature bits reported by PARADISE_IOC_HELLO */
#define PARADISE_FEAT_READ		(1u << 0)
#define PARADISE_FEAT_WRITE		(1u << 1)
#define PARADISE_FEAT_BATCH_READ	(1u << 2)
#define PARADISE_FEAT_PROC		(1u << 3)
#define PARADISE_FEAT_MODULE_BASE	(1u << 4)
#define PARADISE_FEAT_TOUCH		(1u << 5)
#define PARADISE_FEAT_HWBP_NOOP		(1u << 6)
#define PARADISE_FEAT_IPI_REGS		(1u << 7)
#define PARADISE_FEAT_IPI_FP		(1u << 8)
#define PARADISE_FEAT_IPI_WRITE		(1u << 9)
#define PARADISE_FEAT_IPI_SAMPLE	(1u << 10)
#define PARADISE_FEAT_TLS		(1u << 11)

#define PARADISE_MAX_BATCH_READ		256u
#define PARADISE_BATCH_DATA_SIZE	(32u * 1024u)
#define PARADISE_BP_MAX_POINTS		16u
#define PARADISE_BP_MAX_RECORDS		256u
#define PARADISE_IPI_SAMPLE_MAX_CAPACITY 4096u

/* ------------------------------------------------------------------ */
/* handshake                                                           */
/* ------------------------------------------------------------------ */
struct pdr_hello {
	pdr_u32 magic;		/* in : PARADISE_ABI_MAGIC */
	pdr_u32 version;	/* out: PARADISE_ABI_VERSION */
	pdr_u32 features;	/* out: PARADISE_FEAT_* */
	pdr_u32 node_len;	/* out: length of the /dev node name */
	pdr_u8  node[16];	/* out: NUL padded node name */
};

/* ------------------------------------------------------------------ */
/* memory                                                              */
/* ------------------------------------------------------------------ */
struct pdr_rw {
	pdr_s32 pid;		/* target process (tgid) */
	pdr_u32 reserved;
	pdr_u64 addr;		/* target address */
	pdr_u64 buf;		/* user buffer (this process) */
	pdr_u64 size;		/* byte count */
};

struct pdr_batch_item {
	pdr_u64 addr;
	pdr_u32 size;
	pdr_u32 reserved;
};

struct pdr_batch_read {
	pdr_s32 pid;
	pdr_u32 count;		/* 1..PARADISE_MAX_BATCH_READ */
	pdr_u64 items;		/* user pointer: struct pdr_batch_item[count] */
	pdr_u64 buf;		/* user pointer: output, size = sum(item.size) */
	pdr_u64 buf_size;
};

/* ------------------------------------------------------------------ */
/* process / module helpers                                            */
/* ------------------------------------------------------------------ */
struct pdr_pid_req {
	pdr_s32 pid;		/* out: found pid, 0 when not found */
	pdr_u32 reserved;
	pdr_u64 name;		/* user pointer: NUL terminated process name */
};

struct pdr_alive_req {
	pdr_s32 pid;		/* in : pid to check */
	pdr_s32 alive;		/* out: 1 alive, 0 gone */
};

struct pdr_list_req {
	pdr_u64 bitmap;		/* user pointer: at least 8192 bytes */
	pdr_u64 bitmap_size;
	pdr_u64 count_out;	/* user pointer: size_t, may be 0 */
};

struct pdr_mod_base {
	pdr_s32 pid;
	pdr_u32 reserved;
	pdr_u64 name;		/* user pointer: module / .so name */
	pdr_u64 base;		/* out: lowest mapping address, 0 if none */
};

struct pdr_tls_req {
	pdr_s32 tid;		/* thread to inspect */
	pdr_u32 main_of;	/* != 0: tid is a tgid, read the group leader */
	pdr_u64 value;		/* out: TPIDR_EL0 */
};

struct pdr_pac_req {
	pdr_s32 tid;
	pdr_u32 kind;		/* 0 PACGA, 1 PACIA */
	pdr_u64 lo;		/* out */
	pdr_u64 hi;		/* out */
	pdr_u32 algo;		/* out */
	pdr_u32 ok;		/* out */
};

/* ------------------------------------------------------------------ */
/* touch                                                               */
/* ------------------------------------------------------------------ */
struct pdr_touch_init {
	pdr_s32 abs_x;		/* screen width  in pixels */
	pdr_s32 abs_y;		/* screen height in pixels */
	pdr_u32 backend;	/* 0 EVDEV, 1 EVDEV_V2, 2 EVENT_POOL */
	pdr_u32 reserved;
};

struct pdr_touch_pt {
	pdr_s32 slot;		/* 0..9 */
	pdr_s32 x;
	pdr_s32 y;
	pdr_u32 op;		/* 0 down, 1 move, 2 up */
	pdr_u32 reserved;
};

struct pdr_touch_evt {
	pdr_u32 command;	/* 2 down, 3 move, 4 up */
	pdr_u32 x;		/* raw device coordinate */
	pdr_u32 y;
	pdr_u32 mask;		/* low 10 bits select slots, 0 -> slot 9 */
};

/* ------------------------------------------------------------------ */
/* breakpoints                                                         */
/* ------------------------------------------------------------------ */
struct pdr_bp_point {
	pdr_u64 address;
	pdr_u32 type;
	pdr_u32 length;
	pdr_u32 scope;
	pdr_u32 reserved;
};

/* mirrors struct paradise_bp_record (848 bytes, align 16) */
struct pdr_bp_record {
	pdr_u8  mask[18];
	pdr_u8  pad0[6];
	pdr_u64 hit_count;
	pdr_u64 pc;
	pdr_u64 lr;
	pdr_u64 sp;
	pdr_u64 orig_x0;
	pdr_s32 syscallno;
	pdr_u32 syscallno_padding;
	pdr_u64 pstate;
	pdr_u64 x[30];
	pdr_u32 fpsr;
	pdr_u32 fpcr;
	pdr_u32 pad1[2];
	pdr_u128 q[32];
};

/* mirrors struct paradise_bp_config (408 bytes) */
struct pdr_bp_config {
	pdr_s32 tgid;
	pdr_u32 point_count;
	pdr_u64 num_brps;
	pdr_u64 num_wrps;
	struct pdr_bp_point points[PARADISE_BP_MAX_POINTS];
};

struct pdr_bp_set {
	pdr_s32 pid;
	pdr_u32 point_count;	/* 1..16 */
	pdr_u64 points;		/* user pointer: struct pdr_bp_point[point_count] */
};

struct pdr_bp_get_config {
	pdr_s32 pid;
	pdr_u32 reserved;
	pdr_u64 config;		/* user pointer: struct pdr_bp_config */
};

struct pdr_bp_records {
	pdr_s32 pid;
	pdr_u32 point_index;
	pdr_u32 start_index;
	pdr_u32 capacity;	/* 1..256 */
	pdr_u64 records;	/* user pointer: struct pdr_bp_record[capacity] */
	pdr_u64 count_out;	/* user pointer: pdr_u32 */
};

struct pdr_bp_set_record {
	pdr_s32 pid;
	pdr_u32 point_index;
	pdr_u32 record_index;	/* 0..255 */
	pdr_u32 reserved;
	pdr_u64 record;		/* user pointer: struct pdr_bp_record */
};

struct pdr_bp_clear {
	pdr_s32 pid;
	pdr_s32 point_index;	/* -1 clears every point */
};

/* ------------------------------------------------------------------ */
/* IPI                                                                 */
/* ------------------------------------------------------------------ */
struct pdr_ipi_regs {
	pdr_u64 x[31];
	pdr_u64 sp;
	pdr_u64 pc;
	pdr_u64 pstate;
	pdr_u32 valid;
	pdr_u32 is_user;
};

struct pdr_ipi_fp_regs {
	struct pdr_ipi_regs gp;
	pdr_u8  q_pad[8];
	pdr_u8  q[32][16];
	pdr_u32 fpsr;
	pdr_u32 fpcr;
	pdr_u64 timestamp_ns;
	pdr_u32 valid;
	pdr_u32 fp_source;
};

struct pdr_ipi_sampler_stats {
	pdr_u64 attempts;
	pdr_u64 valid;
	pdr_u64 not_running;
	pdr_u64 invalid;
	pdr_u64 send_errors;
	pdr_u64 coalesced;
	pdr_u64 overwritten;
	pdr_u32 tid;
	pdr_u32 running;
	pdr_u32 capacity;
	pdr_u32 buffered;
};

struct pdr_ipi_read {
	pdr_s32 tid;
	pdr_u32 reserved;
	pdr_u64 out;		/* user pointer: regs / fp_regs */
};

struct pdr_ipi_write_reg {
	pdr_s32 tid;
	pdr_u32 reg_idx;	/* 0..30 */
	pdr_u64 value;
};

struct pdr_ipi_write_qreg {
	pdr_s32 tid;
	pdr_u32 reg_idx;	/* 0..31 */
	pdr_u64 value;		/* user pointer: 16 bytes */
};

struct pdr_ipi_write_pc {
	pdr_s32 tid;
	pdr_u32 reserved;
	pdr_u64 target_pc;
};

struct pdr_ipi_sample_start {
	pdr_s32 tid;
	pdr_u32 interval_us;	/* 100..1000000, 0 = default */
	pdr_u32 jitter_pct;	/* 0..50 */
	pdr_u32 max_samples;	/* 1..4096, 0 = default */
};

struct pdr_ipi_sample_fetch {
	pdr_u32 capacity;	/* 1..4096 */
	pdr_u32 fetched;	/* out: number of regs frames written */
	pdr_u32 dropped;	/* out: dropped counter (cleared after read) */
	pdr_u32 ok;		/* out: 1 when the call itself succeeded */
	pdr_u64 out;		/* user pointer: struct pdr_ipi_regs[capacity] */
};

/* ------------------------------------------------------------------ */
/* experimental features the driver answers with -EOPNOTSUPP           */
/* ------------------------------------------------------------------ */
struct pdr_feature_req {
	pdr_s32 pid;
	pdr_u32 a;
	pdr_u64 b;
	pdr_u64 c;
	pdr_u64 d;
};

/* ------------------------------------------------------------------ */
/* ioctl numbers                                                       */
/* ------------------------------------------------------------------ */
#define PARADISE_IOC_HELLO		_IOWR(PARADISE_IOC_MAGIC, 0,  struct pdr_hello)
#define PARADISE_IOC_READ		_IOWR(PARADISE_IOC_MAGIC, 1,  struct pdr_rw)
#define PARADISE_IOC_WRITE		_IOWR(PARADISE_IOC_MAGIC, 2,  struct pdr_rw)
#define PARADISE_IOC_READ_BATCH		_IOWR(PARADISE_IOC_MAGIC, 3,  struct pdr_batch_read)
#define PARADISE_IOC_GET_PID		_IOWR(PARADISE_IOC_MAGIC, 4,  struct pdr_pid_req)
#define PARADISE_IOC_IS_ALIVE		_IOWR(PARADISE_IOC_MAGIC, 5,  struct pdr_alive_req)
#define PARADISE_IOC_LIST_PROCS		_IOWR(PARADISE_IOC_MAGIC, 6,  struct pdr_list_req)
#define PARADISE_IOC_MODULE_BASE	_IOWR(PARADISE_IOC_MAGIC, 7,  struct pdr_mod_base)
#define PARADISE_IOC_GET_TLS		_IOWR(PARADISE_IOC_MAGIC, 8,  struct pdr_tls_req)
#define PARADISE_IOC_PAC			_IOWR(PARADISE_IOC_MAGIC, 9,  struct pdr_pac_req)
#define PARADISE_IOC_TOUCH_INIT		_IOWR(PARADISE_IOC_MAGIC, 10, struct pdr_touch_init)
#define PARADISE_IOC_TOUCH_POINT	_IOWR(PARADISE_IOC_MAGIC, 11, struct pdr_touch_pt)
#define PARADISE_IOC_TOUCH_RAW		_IOWR(PARADISE_IOC_MAGIC, 12, struct pdr_touch_evt)
#define PARADISE_IOC_HWBP_SET		_IOWR(PARADISE_IOC_MAGIC, 13, struct pdr_bp_set)
#define PARADISE_IOC_HWBP_REMOVE	_IOWR(PARADISE_IOC_MAGIC, 14, struct pdr_bp_clear)
#define PARADISE_IOC_HWBP_GET_CONFIG	_IOWR(PARADISE_IOC_MAGIC, 15, struct pdr_bp_get_config)
#define PARADISE_IOC_HWBP_GET_RECORDS	_IOWR(PARADISE_IOC_MAGIC, 16, struct pdr_bp_records)
#define PARADISE_IOC_HWBP_SET_RECORD	_IOWR(PARADISE_IOC_MAGIC, 17, struct pdr_bp_set_record)
#define PARADISE_IOC_HWBP_CLEAR_RECORDS	_IOWR(PARADISE_IOC_MAGIC, 18, struct pdr_bp_clear)
#define PARADISE_IOC_PTEBP_SET		_IOWR(PARADISE_IOC_MAGIC, 19, struct pdr_bp_set)
#define PARADISE_IOC_PTEBP_REMOVE	_IOWR(PARADISE_IOC_MAGIC, 20, struct pdr_bp_clear)
#define PARADISE_IOC_PTEBP_GET_CONFIG	_IOWR(PARADISE_IOC_MAGIC, 21, struct pdr_bp_get_config)
#define PARADISE_IOC_PTEBP_GET_RECORDS	_IOWR(PARADISE_IOC_MAGIC, 22, struct pdr_bp_records)
#define PARADISE_IOC_PTEBP_SET_RECORD	_IOWR(PARADISE_IOC_MAGIC, 23, struct pdr_bp_set_record)
#define PARADISE_IOC_PTEBP_CLEAR_RECORDS _IOWR(PARADISE_IOC_MAGIC, 24, struct pdr_bp_clear)
#define PARADISE_IOC_PTEBP_COORDS	_IOWR(PARADISE_IOC_MAGIC, 25, struct pdr_feature_req)
#define PARADISE_IOC_CLONEBP_SET	_IOWR(PARADISE_IOC_MAGIC, 26, struct pdr_bp_set)
#define PARADISE_IOC_CLONEBP_REMOVE	_IOWR(PARADISE_IOC_MAGIC, 27, struct pdr_bp_clear)
#define PARADISE_IOC_CLONEBP_GET_CONFIG	_IOWR(PARADISE_IOC_MAGIC, 28, struct pdr_bp_get_config)
#define PARADISE_IOC_CLONEBP_GET_RECORDS _IOWR(PARADISE_IOC_MAGIC, 29, struct pdr_bp_records)
#define PARADISE_IOC_CLONEBP_SET_RECORD	_IOWR(PARADISE_IOC_MAGIC, 30, struct pdr_bp_set_record)
#define PARADISE_IOC_CLONEBP_CLEAR_RECORDS _IOWR(PARADISE_IOC_MAGIC, 31, struct pdr_bp_clear)
#define PARADISE_IOC_IPI_READ_REGS	_IOWR(PARADISE_IOC_MAGIC, 32, struct pdr_ipi_read)
#define PARADISE_IOC_IPI_READ_FP	_IOWR(PARADISE_IOC_MAGIC, 33, struct pdr_ipi_read)
#define PARADISE_IOC_IPI_WRITE_REG	_IOWR(PARADISE_IOC_MAGIC, 34, struct pdr_ipi_write_reg)
#define PARADISE_IOC_IPI_WRITE_QREG	_IOWR(PARADISE_IOC_MAGIC, 35, struct pdr_ipi_write_qreg)
#define PARADISE_IOC_IPI_WRITE_PC	_IOWR(PARADISE_IOC_MAGIC, 36, struct pdr_ipi_write_pc)
#define PARADISE_IOC_IPI_SAMPLE_START	_IOWR(PARADISE_IOC_MAGIC, 37, struct pdr_ipi_sample_start)
#define PARADISE_IOC_IPI_SAMPLE_STOP	_IOWR(PARADISE_IOC_MAGIC, 38, struct pdr_feature_req)
#define PARADISE_IOC_IPI_SAMPLE_FETCH	_IOWR(PARADISE_IOC_MAGIC, 39, struct pdr_ipi_sample_fetch)
#define PARADISE_IOC_IPI_SAMPLE_STATS	_IOWR(PARADISE_IOC_MAGIC, 40, struct pdr_ipi_sampler_stats)
#define PARADISE_IOC_GYRO			_IOWR(PARADISE_IOC_MAGIC, 41, struct pdr_feature_req)
#define PARADISE_IOC_UDP			_IOWR(PARADISE_IOC_MAGIC, 42, struct pdr_feature_req)
#define PARADISE_IOC_MSM			_IOWR(PARADISE_IOC_MAGIC, 43, struct pdr_feature_req)

#endif /* _PARADISE_ABI_H */
