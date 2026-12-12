// SPDX-License-Identifier: GPL-2.0
/*
 * wattguard_kmod.c - Minimal out-of-tree Linux kernel module build scaffold.
 *
 * Milestone 2 (Issues #7 and #11) will turn this placeholder into a real
 * /dev/wattguard character device streaming scheduler workload events.
 */

#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Andrea Pallotta");
MODULE_DESCRIPTION("wattguard kernel telemetry module");
MODULE_VERSION("0.1.0");

static int __init wattguard_kmod_init(void)
{
	pr_info("wattguard_kmod: loaded\n");
	return 0;
}

static void __exit wattguard_kmod_exit(void)
{
	pr_info("wattguard_kmod: unloaded\n");
}

module_init(wattguard_kmod_init);
module_exit(wattguard_kmod_exit);
