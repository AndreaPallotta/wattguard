// SPDX-License-Identifier: GPL-2.0
/*
 * wattguard_kmod.c - /dev/wattguard miscdevice character driver.
 *
 * Part 1 (#7): miscdevice registration, open/release, ioctl stats.
 * Part 2 (#11): sched_process_exec / sched_process_exit tracepoints,
 * spinlock-protected power-of-2 ring buffer, wait_queue, blocking/non-blocking
 * read(), and poll().
 */

#include <linux/atomic.h>
#include <linux/binfmts.h>
#include <linux/build_bug.h>
#include <linux/capability.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/poll.h>
#include <linux/sched.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/tracepoint.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

#include "wattguard/kmod_uapi.h"

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Andrea Pallotta");
MODULE_DESCRIPTION("wattguard kernel telemetry module");
MODULE_VERSION("0.2.0");

#define WG_RING_CAPACITY 256U
#define WG_RING_MASK (WG_RING_CAPACITY - 1U)

struct wg_ring {
	struct wg_proc_event entries[WG_RING_CAPACITY];
	u32 head;
	u32 tail;
	u32 count;
};

static struct wg_ring wg_ring;
static DEFINE_SPINLOCK(wg_ring_lock);
static DECLARE_WAIT_QUEUE_HEAD(wg_waitq);

static struct tracepoint *wg_tp_exec;
static struct tracepoint *wg_tp_exit;

static atomic_t wg_active_opens = ATOMIC_INIT(0);
static atomic64_t wg_total_opens = ATOMIC64_INIT(0);
static atomic64_t wg_total_reads = ATOMIC64_INIT(0);
static atomic64_t wg_events_emitted = ATOMIC64_INIT(0);
static atomic64_t wg_events_dropped = ATOMIC64_INIT(0);

static void wg_ring_push(const struct wg_proc_event *ev)
{
	unsigned long flags;

	spin_lock_irqsave(&wg_ring_lock, flags);
	if (wg_ring.count == WG_RING_CAPACITY) {
		atomic64_inc(&wg_events_dropped);
		spin_unlock_irqrestore(&wg_ring_lock, flags);
		return;
	}

	wg_ring.entries[wg_ring.tail] = *ev;
	wg_ring.tail = (wg_ring.tail + 1U) & WG_RING_MASK;
	wg_ring.count++;
	atomic64_inc(&wg_events_emitted);
	spin_unlock_irqrestore(&wg_ring_lock, flags);

	wake_up_interruptible(&wg_waitq);
}

static bool wg_ring_has_data(void)
{
	unsigned long flags;
	bool has_data;

	spin_lock_irqsave(&wg_ring_lock, flags);
	has_data = wg_ring.count > 0U;
	spin_unlock_irqrestore(&wg_ring_lock, flags);
	return has_data;
}

static bool wg_ring_pop(struct wg_proc_event *out)
{
	unsigned long flags;

	spin_lock_irqsave(&wg_ring_lock, flags);
	if (wg_ring.count == 0U) {
		spin_unlock_irqrestore(&wg_ring_lock, flags);
		return false;
	}

	*out = wg_ring.entries[wg_ring.head];
	wg_ring.head = (wg_ring.head + 1U) & WG_RING_MASK;
	wg_ring.count--;
	spin_unlock_irqrestore(&wg_ring_lock, flags);
	return true;
}

static void wg_probe_sched_exec(void *data, struct task_struct *p,
				pid_t old_pid, struct linux_binprm *bprm)
{
	struct wg_proc_event ev;

	(void)data;
	(void)old_pid;
	(void)bprm;

	memset(&ev, 0, sizeof(ev));
	ev.timestamp_ns = ktime_get_boottime_ns();
	ev.pid = (u32)task_pid_nr(p);
	ev.tgid = (u32)task_tgid_nr(p);
	ev.event_type = WG_EVENT_EXEC;
	ev.reserved = 0;
	get_task_comm(ev.comm, p);
	wg_ring_push(&ev);
}

static void wg_probe_sched_exit(void *data, struct task_struct *p,
				bool group_dead)
{
	struct wg_proc_event ev;

	(void)data;
	(void)group_dead;

	memset(&ev, 0, sizeof(ev));
	ev.timestamp_ns = ktime_get_boottime_ns();
	ev.pid = (u32)task_pid_nr(p);
	ev.tgid = (u32)task_tgid_nr(p);
	ev.event_type = WG_EVENT_EXIT;
	ev.reserved = 0;
	get_task_comm(ev.comm, p);
	wg_ring_push(&ev);
}

static void wg_find_tracepoints(struct tracepoint *tp, void *priv)
{
	(void)priv;

	if (strcmp(tp->name, "sched_process_exec") == 0)
		wg_tp_exec = tp;
	else if (strcmp(tp->name, "sched_process_exit") == 0)
		wg_tp_exit = tp;
}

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
	(void)inode;
	(void)file;
	atomic_dec(&wg_active_opens);
	return 0;
}

static ssize_t wattguard_read(struct file *file, char __user *buf, size_t count,
			      loff_t *ppos)
{
	struct wg_proc_event ev;
	int ret;

	(void)ppos;
	memset(&ev, 0, sizeof(ev));

	if (count < sizeof(ev))
		return -EINVAL;

	if (!access_ok(buf, sizeof(ev)))
		return -EFAULT;

	for (;;) {
		if (wg_ring_pop(&ev))
			break;

		if (file->f_flags & O_NONBLOCK)
			return -EAGAIN;

		ret = wait_event_interruptible(wg_waitq, wg_ring_has_data());
		if (ret)
			return ret;
	}

	if (copy_to_user(buf, &ev, sizeof(ev))) {
		atomic64_inc(&wg_events_dropped);
		return -EFAULT;
	}

	atomic64_inc(&wg_total_reads);
	return (ssize_t)sizeof(ev);
}

static __poll_t wattguard_poll(struct file *file, poll_table *wait)
{
	poll_wait(file, &wg_waitq, wait);
	return wg_ring_has_data() ? (EPOLLIN | EPOLLRDNORM) : 0;
}

static long wattguard_ioctl(struct file *file, unsigned int cmd,
			    unsigned long arg)
{
	(void)file;

	switch (cmd) {
	case WG_IOC_GET_STATS: {
		struct wg_kmod_stats stats;

		memset(&stats, 0, sizeof(stats));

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
	.poll = wattguard_poll,
	.unlocked_ioctl = wattguard_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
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
	BUILD_BUG_ON((WG_RING_CAPACITY & WG_RING_MASK) != 0);

	for_each_kernel_tracepoint(wg_find_tracepoints, NULL);
	if (!wg_tp_exec || !wg_tp_exit) {
		pr_err("wattguard_kmod: required sched tracepoints not found\n");
		return -ENOENT;
	}

	ret = tracepoint_probe_register(wg_tp_exec, wg_probe_sched_exec, NULL);
	if (ret) {
		pr_err("wattguard_kmod: failed to hook sched_process_exec: %d\n",
		       ret);
		return ret;
	}

	ret = tracepoint_probe_register(wg_tp_exit, wg_probe_sched_exit, NULL);
	if (ret) {
		pr_err("wattguard_kmod: failed to hook sched_process_exit: %d\n",
		       ret);
		tracepoint_probe_unregister(wg_tp_exec, wg_probe_sched_exec,
					    NULL);
		tracepoint_synchronize_unregister();
		return ret;
	}

	ret = misc_register(&wattguard_miscdev);
	if (ret) {
		pr_err("wattguard_kmod: misc_register failed: %d\n", ret);
		tracepoint_probe_unregister(wg_tp_exit, wg_probe_sched_exit,
					    NULL);
		tracepoint_probe_unregister(wg_tp_exec, wg_probe_sched_exec,
					    NULL);
		tracepoint_synchronize_unregister();
		return ret;
	}

	pr_info("wattguard_kmod: registered /dev/%s (minor=%d, ring=%u)\n",
		WG_DEVICE_NAME, wattguard_miscdev.minor, WG_RING_CAPACITY);
	return 0;
}

static void __exit wattguard_kmod_exit(void)
{
	misc_deregister(&wattguard_miscdev);
	tracepoint_probe_unregister(wg_tp_exit, wg_probe_sched_exit, NULL);
	tracepoint_probe_unregister(wg_tp_exec, wg_probe_sched_exec, NULL);
	tracepoint_synchronize_unregister();
	pr_info("wattguard_kmod: unloaded\n");
}

module_init(wattguard_kmod_init);
module_exit(wattguard_kmod_exit);
