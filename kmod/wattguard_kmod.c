// SPDX-License-Identifier: GPL-2.0
/*
 * wattguard_kmod.c - /dev/wattguard miscdevice character driver.
 *
 * Part 1 (#7): Implements open, release, read (copy_to_user), and
 * unlocked_ioctl (WG_IOC_GET_STATS / WG_IOC_RESET_STATS).
 */

#include <linux/atomic.h>
#include <linux/build_bug.h>
#include <linux/capability.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/uaccess.h>

#include "wattguard/kmod_uapi.h"

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Andrea Pallotta");
MODULE_DESCRIPTION("wattguard kernel telemetry module");
MODULE_VERSION("0.1.0");

static atomic_t wg_active_opens = ATOMIC_INIT(0);
static atomic64_t wg_total_opens = ATOMIC64_INIT(0);
static atomic64_t wg_total_reads = ATOMIC64_INIT(0);
static atomic64_t wg_events_emitted = ATOMIC64_INIT(0);
static atomic64_t wg_events_dropped = ATOMIC64_INIT(0);

static int wattguard_open(struct inode *inode, struct file *file)
{
	int ret = nonseekable_open(inode, file);
	if (ret)
		return ret;

	atomic_inc(&wg_active_opens);
	atomic64_inc(&wg_total_opens);
	return 0;
}

static int wattguard_release(struct inode *inode, struct file *file)
{
	atomic_dec(&wg_active_opens);
	return 0;
}

static ssize_t wattguard_read(struct file *file, char __user *buf, size_t count,
			      loff_t *ppos)
{
	struct wg_proc_event ev = { 0 };

	if (count < sizeof(ev))
		return -EINVAL;

	ev.timestamp_ns = ktime_get_boottime_ns();
	ev.pid = (u32)task_pid_nr(current);
	ev.tgid = (u32)task_tgid_nr(current);
	ev.event_type = WG_EVENT_HEARTBEAT;
	ev.reserved = 0;
	get_task_comm(ev.comm, current);

	if (copy_to_user(buf, &ev, sizeof(ev)))
		return -EFAULT;

	atomic64_inc(&wg_total_reads);
	atomic64_inc(&wg_events_emitted);
	return (ssize_t)sizeof(ev);
}

static long wattguard_ioctl(struct file *file, unsigned int cmd,
			    unsigned long arg)
{
	switch (cmd) {
	case WG_IOC_GET_STATS: {
		struct wg_kmod_stats stats = { 0 };

		stats.abi_version = WG_KMOD_ABI_VERSION;
		stats.active_opens = (u32)atomic_read(&wg_active_opens);
		stats.total_opens = (u64)atomic64_read(&wg_total_opens);
		stats.total_reads = (u64)atomic64_read(&wg_total_reads);
		stats.events_emitted = (u64)atomic64_read(&wg_events_emitted);
		stats.events_dropped = (u64)atomic64_read(&wg_events_dropped);

		if (copy_to_user((void __user *)arg, &stats, sizeof(stats)))
			return -EFAULT;
		return 0;
	}
	case WG_IOC_RESET_STATS:
		if (!capable(CAP_SYS_ADMIN))
			return -EPERM;

		atomic64_set(&wg_total_opens, 0);
		atomic64_set(&wg_total_reads, 0);
		atomic64_set(&wg_events_emitted, 0);
		atomic64_set(&wg_events_dropped, 0);
		return 0;
	default:
		return -ENOTTY;
	}
}

static const struct file_operations wattguard_fops = {
	.owner = THIS_MODULE,
	.open = wattguard_open,
	.release = wattguard_release,
	.read = wattguard_read,
	.unlocked_ioctl = wattguard_ioctl,
};

static struct miscdevice wattguard_miscdev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = WG_DEVICE_NAME,
	.fops = &wattguard_fops,
	.mode = 0440,
};

static int __init wattguard_kmod_init(void)
{
	int ret;

	BUILD_BUG_ON(sizeof(struct wg_proc_event) != 40);
	BUILD_BUG_ON(sizeof(struct wg_kmod_stats) != 40);
	BUILD_BUG_ON(WG_COMM_LEN != TASK_COMM_LEN);

	ret = misc_register(&wattguard_miscdev);
	if (ret) {
		pr_err("wattguard_kmod: misc_register failed: %d\n", ret);
		return ret;
	}

	pr_info("wattguard_kmod: registered /dev/%s (minor=%d)\n",
		WG_DEVICE_NAME, wattguard_miscdev.minor);
	return 0;
}

static void __exit wattguard_kmod_exit(void)
{
	misc_deregister(&wattguard_miscdev);
	pr_info("wattguard_kmod: unloaded\n");
}

module_init(wattguard_kmod_init);
module_exit(wattguard_kmod_exit);
