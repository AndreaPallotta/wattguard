/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef WATTGUARD_KMOD_UAPI_H
#define WATTGUARD_KMOD_UAPI_H

#include <linux/ioctl.h>
#include <linux/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WG_DEVICE_NAME "wattguard"
#define WG_DEVICE_PATH "/dev/wattguard"
#define WG_COMM_LEN 16U
#define WG_KMOD_ABI_VERSION 1U
#define WG_IOC_MAGIC 'W'

#define WG_EVENT_HEARTBEAT 0U
#define WG_EVENT_EXEC 1U
#define WG_EVENT_EXIT 2U

enum wg_event_type {
	WG_EVT_HEARTBEAT = WG_EVENT_HEARTBEAT,
	WG_EVT_EXEC = WG_EVENT_EXEC,
	WG_EVT_EXIT = WG_EVENT_EXIT,
};

struct wg_proc_event {
	__u64 timestamp_ns;
	__u32 pid;
	__u32 tgid;
	__u32 event_type;
	__u32 reserved;
	char comm[WG_COMM_LEN];
};

struct wg_kmod_stats {
	__u32 abi_version;
	__u32 active_opens;
	__u64 total_opens;
	__u64 total_reads;
	__u64 events_emitted;
	__u64 events_dropped;
};

#define WG_IOC_GET_STATS _IOR(WG_IOC_MAGIC, 1, struct wg_kmod_stats)
#define WG_IOC_RESET_STATS _IO(WG_IOC_MAGIC, 2)

#ifdef __cplusplus
}
#endif

#endif /* WATTGUARD_KMOD_UAPI_H */
