/* SPDX-License-Identifier: GPL-2.0 */
/*
 * TwT driver kernel-side ABI header.
 *
 * Binary layout / ioctl numbers match the reference TwT user-space "kernel.h"
 * 1:1 (struct sizes verified with BUILD_BUG_ON in the sources).
 */
#ifndef _TWT_ABI_H
#define _TWT_ABI_H

#include <linux/types.h>
#include <linux/ioctl.h>

/* Every ioctl command shares the 'T' magic. */
#define TWT_MARK 'T'

/*
 * Generic request, matches user-space:
 *   struct _request { pid_t pid; uintptr_t addr; void *buffer; size_t size; };
 * (32 bytes with natural alignment)
 */
struct twt_request {
	int32_t pid;
	uint32_t __pad;
	__u64 addr;
	__u64 buffer;
	__u64 size;
};

#define GET_PID        _IOW(TWT_MARK, 0, struct twt_request)
#define MODULE_BASE    _IOW(TWT_MARK, 1, struct twt_request)
#define MODULE_BSS     _IOW(TWT_MARK, 3, struct twt_request)
#define READ_MEM       _IOW(TWT_MARK, 4, struct twt_request)
#define WRITE_MEM      _IOW(TWT_MARK, 5, struct twt_request)
#define READ_MEM_V2    _IOW(TWT_MARK, 11, struct twt_request)

/* ---------------------------------------------------------------- touch */

struct twt_touch_event {
	int32_t slot;
	int32_t x;
	int32_t y;
};

#define TOUCH_INIT         _IOW(TWT_MARK, 6, struct twt_touch_event)
#define TOUCH_DOWN         _IOW(TWT_MARK, 7, struct twt_touch_event)
#define TOUCH_UP           _IOW(TWT_MARK, 8, struct twt_touch_event)

#define MAX_TOUCH_DEVICES  16

struct twt_touch_device_info {
	char name[64];
	int32_t index;
	int32_t bus;
	int32_t vendor;
	int32_t product;
	int32_t version;
	int32_t max_x;
	int32_t max_y;
};

struct twt_touch_device_list {
	int32_t count;
	struct twt_touch_device_info devices[MAX_TOUCH_DEVICES];
};

#define TOUCH_LIST_DEVICES _IOWR(TWT_MARK, 14, struct twt_touch_device_list)

/* ----------------------------------------------------------------- gyro */

struct twt_gyro_config {
	__u32 enable;
	__u32 x;   /* float bits */
	__u32 y;   /* float bits */
};

#define GYRO_INIT          _IOW(TWT_MARK, 9, int)
#define GYRO_CONFIG        _IOWR(TWT_MARK, 10, struct twt_gyro_config)

/* ---------------------------------------------------------- tls / pacga */

struct twt_tls_request {
	int32_t pid;
	int32_t tid;
	__u64 tls_value;
	int32_t result;
	__u32 reserved;
};

struct twt_pacga_request {
	int32_t pid;
	__u32 reserved0;
	__u64 value;
	__u64 modifier;
	__u64 result_pac;
	int32_t ok;
	__u32 reserved1;
};

#define GET_THREAD_TLS     _IOWR(TWT_MARK, 12, struct twt_tls_request)
#define EXEC_PACGA         _IOWR(TWT_MARK, 13, struct twt_pacga_request)

/* ----------------------------------------------------------- file hiding */

#define TWT_FILE_HIDE_DIRECTORY_MAX 256
#define TWT_FILE_HIDE_KEYWORD_MAX   128

struct twt_file_hide_config {
	char directory[TWT_FILE_HIDE_DIRECTORY_MAX];
	char keyword[TWT_FILE_HIDE_KEYWORD_MAX];
	__u32 enabled;
};

struct twt_file_hide_status {
	char directory[TWT_FILE_HIDE_DIRECTORY_MAX];
	char keyword[TWT_FILE_HIDE_KEYWORD_MAX];
	__u32 enabled;
	__u32 hook_active;
};

#define FILE_HIDE_INIT     _IO(TWT_MARK, 34)
#define FILE_HIDE_SET      _IOW(TWT_MARK, 31, struct twt_file_hide_config)
#define FILE_HIDE_CLEAR    _IO(TWT_MARK, 32)
#define FILE_HIDE_STATUS   _IOR(TWT_MARK, 33, struct twt_file_hide_status)

#define FH_MAX_PATHNAME    256

struct fh_path_request {
	char pathname[FH_MAX_PATHNAME];
};

struct fh_counts {
	__u32 path_count;
	__u32 hooks_installed;
};

#define FH_ADD_PATH        _IOW(TWT_MARK, 40, struct fh_path_request)
#define FH_DEL_PATH        _IOW(TWT_MARK, 41, struct fh_path_request)
#define FH_CLEAR_ALL       _IO(TWT_MARK, 49)
#define FH_GET_COUNTS      _IOR(TWT_MARK, 50, struct fh_counts)

/* ----------------------------------------------------------- UDP capture */

#define TWT_UDP_CAP_MAX_PAYLOAD 2048U
#define TWT_UDP_CAP_READ_MAX    32U
#define TWT_UDP_CAP_F_TRUNC     (1U << 0)

struct twt_udp_cap_packet {
	__u64 seq;
	__u64 ts_ns;
	__u32 src_ip;
	__u32 dst_ip;
	__u16 src_port;
	__u16 dst_port;
	__u16 payload_len;
	__u16 flags;
	__u32 sock_uid;
	__u32 reserved;
	__u8  payload[TWT_UDP_CAP_MAX_PAYLOAD];
};

struct twt_udp_cap_init_req {
	int32_t  pid;
	__u32 reserved0;
	__u16 min_payload;
	__u16 max_payload;
	__u32 reserved1;
};

struct twt_udp_cap_read_req {
	__u64 buf;
	__u32 max_count;
	__u32 out_count;
	__u64 overflow;
	__u64 captured;
	__u32 reserved;
};

#define TWT_UDP_CAP_BIND_ABI_VERSION 1U

struct twt_udp_cap_bind_req {
	__u32 version;
	int32_t pid;
	int32_t target_fd;
	__u32 flags;
	__u64 out_generation;
	__u64 out_cutover_ns;
	__u64 reserved[2];
};

#define TWT_UDP_CAP_READ_ABI_VERSION 1U
#define TWT_UDP_CAP_STATE_RUNNING      (1U << 0)
#define TWT_UDP_CAP_STATE_EXACT_BOUND  (1U << 1)

struct twt_udp_cap_read_v2_req {
	__u32 version;
	__u32 reserved;
	__u64 buf;
	__u32 max_count;
	__u32 out_count;
	__u64 overflow;
	__u64 captured;
	__u64 generation;
	__u64 cutover_ns;
	__u32 out_flags;
	__u32 reserved2;
};

#define UDP_CAP_ENABLE_CMD  _IOW(TWT_MARK, 60, struct twt_udp_cap_init_req)
#define UDP_CAP_READ_CMD    _IOWR(TWT_MARK, 61, struct twt_udp_cap_read_req)
#define UDP_CAP_STOP_CMD    _IO(TWT_MARK, 62)
#define UDP_CAP_BIND_FD_CMD _IOWR(TWT_MARK, 63, struct twt_udp_cap_bind_req)
#define UDP_CAP_READ_V2_CMD _IOWR(TWT_MARK, 64, struct twt_udp_cap_read_v2_req)

/* ------------------------------------------------------ hardware breakpoints */

#define BP_INIT_CMD        _IO(TWT_MARK, 19)
#define BP_CHECK_INITED    _IO(TWT_MARK, 30)
#define BP_GET_NUM_BRPS    _IO(TWT_MARK, 20)
#define BP_GET_NUM_WRPS    _IO(TWT_MARK, 21)
#define BP_INST            _IOWR(TWT_MARK, 22, char *)
#define BP_UNINST          _IOW(TWT_MARK, 23, char *)
#define BP_SUSPEND         _IOW(TWT_MARK, 24, char *)
#define BP_RESUME          _IOW(TWT_MARK, 25, char *)
#define BP_GET_HIT_COUNT   _IOWR(TWT_MARK, 26, char *)
#define BP_MODIFY          _IOW(TWT_MARK, 27, char *)
#define BP_GET_HIT_ITEMS   _IOWR(TWT_MARK, 28, char *)

#define HW_BREAKPOINT_LEN_1 1
#define HW_BREAKPOINT_LEN_2 2
#define HW_BREAKPOINT_LEN_4 4
#define HW_BREAKPOINT_LEN_8 8

#define HW_BREAKPOINT_EMPTY   0
#define HW_BREAKPOINT_R       1
#define HW_BREAKPOINT_W       2
#define HW_BREAKPOINT_RW      3
#define HW_BREAKPOINT_X       4

#define REG_MODIFY_X(N)     (1ULL << (N))
#define REG_MODIFY_SP       (1ULL << 31)
#define REG_MODIFY_PC       (1ULL << 32)
#define REG_MODIFY_PSTATE   (1ULL << 33)

#define BP_FLAG_RECORD      0x1

struct bp_user_pt_regs {
	__u64 regs[31];
	__u64 sp;
	__u64 pc;
	__u64 pstate;
	__u64 orig_x0;
	__u64 syscallno;
	__uint128_t vregs[32];
} __attribute__((packed));

struct bp_hit_item {
	__u64 task_id;
	__u64 hit_addr;
	__u64 hit_time;
	struct bp_user_pt_regs regs_info;
} __attribute__((packed));

struct bp_get_hit_count_arg {
	__u64 handle;
	__u64 hit_total_count;
	__u64 hit_item_arr_count;
} __attribute__((packed));

struct bp_get_hit_items_args {
	__u64 handle;
	__u64 user_buffer_ptr;
	__u64 max_bytes;
	__u64 items_copied;
} __attribute__((packed));

struct bp_inst_args {
	int32_t pid;
	__u64 addr;
	__u32 bp_len;
	__u32 bp_type;
	__u64 reg_modify_mask;
	__u64 fp_reg_modify_mask;
	__u64 regs_to_set_ptr;
	__u32 flags;
} __attribute__((packed));

struct bp_modify_args {
	__u64 handle;
	__u64 reg_modify_mask;
	__u64 fp_reg_modify_mask;
	__u64 regs_to_set_ptr;
} __attribute__((packed));

/* ------------------------------------------------------------ sf groups */

#define TWT_SF_GROUPS_ABI_VERSION  1U
#define TWT_SF_GROUP_INPUT         (1U << 0)
#define TWT_SF_GROUP_INET          (1U << 1)
#define TWT_SF_GROUP_REQUIRED      (TWT_SF_GROUP_INPUT | TWT_SF_GROUP_INET)

struct twt_sf_groups_req {
	__u32 abi_version;
	__u32 reserved;
	__u32 out_present;
	__u32 out_added;
	__u32 out_group_count;
	__u32 out_reserved[3];
};

#define SF_GROUPS_ACQUIRE _IOWR(TWT_MARK, 70, struct twt_sf_groups_req)

#endif /* _TWT_ABI_H */
