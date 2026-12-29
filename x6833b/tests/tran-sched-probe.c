// SPDX-License-Identifier: GPL-2.0-only
/* Export consumer for a diskless, marked scheduler test. No physical devices. */
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/sched.h>
#include <linux/uaccess.h>
#include "tran_sched.h"

struct tran_sched_query {
	int scene, uid, cold, animation, animation_task, cpu, hook_cpu;
	struct tran_sched_key keys[TRAN_SCHED_KEYS];
};

#define TRAN_SCHED_QUERY _IOR('s', 1, struct tran_sched_query)

static long query(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct tran_sched_query q = { .hook_cpu = 1234 };

	if (cmd != TRAN_SCHED_QUERY)
		return -ENOTTY;
	q.scene = READ_ONCE(global_scene);
	q.uid = READ_ONCE(global_uid);
	q.cold = is_cold_launch_key_task(current);
	q.animation = is_animation_scene();
	q.animation_task = is_animation_key_task(current);
	q.cpu = select_key_tasks_ux_cpu(current);
	tran_select_task_rq_fair(NULL, current, 0, 0, 0, &q.hook_cpu);
	/* No concurrent control writer runs while the client snapshots this test
	 * data export; the product's own readers use its state lock.
	 */
	memcpy(q.keys, key_task_list, sizeof(q.keys));
	return copy_to_user((void __user *)arg, &q, sizeof(q)) ? -EFAULT : 0;
}

static const struct file_operations query_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = query,
	.llseek = noop_llseek,
};

static struct miscdevice query_device = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "tran_sched_probe",
	.fops = &query_fops,
	.mode = 0600,
};

static int __init query_init(void)
{
	struct device_node *marker = of_find_node_by_path("/tran-sched-fixture");
	const char *model;

	if (!marker)
		return -ENODEV;
	of_node_put(marker);
	if (of_property_read_string(of_root, "model", &model) || strcmp(model, "linux,dummy-virt"))
		return -ENODEV;
	return misc_register(&query_device);
}

static void __exit query_exit(void)
{
	misc_deregister(&query_device);
}

module_init(query_init);
module_exit(query_exit);
MODULE_LICENSE("GPL");
