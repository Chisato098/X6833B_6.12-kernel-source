// SPDX-License-Identifier: GPL-2.0-only
/* Diskless virt only. Exercise live arbitration, policy and thermal callbacks. */
#include <linux/delay.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/thermal.h>
#include "x6833b_performance.h"

static int checks, failure;

static void check(bool ok, int line)
{
	if (!ok && !failure) {
		pr_err("PERF-FAIL:%d\n", line);
		failure = line;
	}
	checks++;
}

#define TEST(expr) check(!!(expr), __LINE__)

static ssize_t set(enum x6833b_key key, const char *value)
{
	return x6833b_fbt_setting(key, value, strlen(value), NULL);
}

static int sensor_read(struct thermal_zone_device *zone, int *temp)
{
	*temp = *(int *)thermal_zone_device_priv(zone);
	return 0;
}

static const struct thermal_zone_device_ops sensor_ops = {
	.get_temp = sensor_read,
};

static int sample(struct x6833b_frame *f)
{
	f->ts += f->period;
	return x6833b_test_frame(f, 50);
}

static void sensor_test(struct x6833b_frame *f)
{
	int pcb = 30000, cpu = 40000;
	struct thermal_zone_device *board, *soc;

	TEST(set(PNP_COMMAND, "4,0,1,1") > 0);
	TEST(set(PNP_COMMAND, "4,7,1000000,0") > 0);
	TEST(set(PNP_COMMAND, "4,2,44000,84000") > 0);
	TEST(set(PNP_COMMAND, "4,3,42000,3000") > 0);
	TEST(set(PNP_COMMAND, "4,4,20,120") > 0);
	TEST(set(PNP_COMMAND, "4,5,50,25") > 0);
	TEST(set(PNP_COMMAND, "4,6,0,1") > 0);
	TEST(sample(f) == 50);
	board = thermal_zone_device_register_with_trips("ap_ntc", NULL, 0, &pcb,
							&sensor_ops, NULL, 0, 0);
	TEST(!IS_ERR(board));
	if (IS_ERR(board))
		return;
	soc = thermal_zone_device_register_with_trips("soc_max", NULL, 0, &cpu,
						      &sensor_ops, NULL, 0, 0);
	TEST(!IS_ERR(soc));
	if (IS_ERR(soc))
		goto out;
	TEST(!thermal_zone_device_enable(board));
	TEST(!thermal_zone_device_enable(soc));
	TEST(sample(f) == 70);
	pcb = 45000;
	usleep_range(3000, 5000);
	thermal_zone_device_update(board, THERMAL_EVENT_UNSPECIFIED);
	TEST(sample(f) == 60);
	pcb = 41000;
	usleep_range(3000, 5000);
	thermal_zone_device_update(board, THERMAL_EVENT_UNSPECIFIED);
	TEST(sample(f) == 60);
	pcb = 38000;
	usleep_range(3000, 5000);
	thermal_zone_device_update(board, THERMAL_EVENT_UNSPECIFIED);
	TEST(sample(f) == 70);
	cpu = 85000;
	thermal_zone_device_update(soc, THERMAL_EVENT_UNSPECIFIED);
	TEST(sample(f) == 50);
	thermal_zone_device_unregister(soc);
out:
	thermal_zone_device_unregister(board);
	TEST(set(PNP_COMMAND, "4,0,0,0") > 0);
}

static void predictions(struct x6833b_frame *f)
{
	char line[128];
	int i;

	TEST(set(PNP_FORECAST, "0") > 0);
	TEST(set(PNP_TASKS, "example,test,1,2") == -EAGAIN);
	TEST(set(PNP_FORECAST, "1") > 0);
	TEST(set(PNP_COMMAND, "2,3,70,0") > 0);
	TEST(set(PNP_COMMAND, "2,3,101,0") == -EINVAL);
	TEST(set(PNP_COMMAND, "3,1,1,0") == -EINVAL);
	TEST(set(PNP_COMMAND, "4,5,0,101") == -EINVAL);
	TEST(set(PNP_COMMAND, "4,4,120,60") == -EINVAL);
	TEST(set(PNP_COMMAND, "4,0,1") == -EINVAL);
	TEST(set(PNP_STATUS, "1,2,0,0") == -EINVAL);
	TEST(set(PNP_STATUS, "1,2,8,0") == -EINVAL);
	TEST(set(PNP_STATUS, "1,2,1,0") > 0);
	TEST(set(PNP_TASKS, "null,test,1,2") == -EINVAL);
	TEST(set(PNP_TASKS, "test,thread,16,2") == -EINVAL);
	TEST(set(PNP_TASKS, "test,thread,1,11") == -EINVAL);
	TEST(set(PNP_TASKS, "example,test,1,2") > 0);
	for (i = 0; i < 9; i++)
		TEST(sample(f) == 50);
	scnprintf(line, sizeof(line), "%s,%s,1,1", current->comm, current->comm);
	TEST(set(PNP_TASKS, line) > 0);
	TEST(set(PNP_TASKS, line) > 0);
	for (i = 0; i < 8; i++) {
		scnprintf(line, sizeof(line), "app%d,worker,1,2", i);
		TEST(set(PNP_TASKS, line) > 0);
	}
	TEST(set(PNP_TASKS, "extra,extra,1,1") == -ENOSPC);
	for (i = 0; i < 6; i++)
		TEST(sample(f) == 50);
	for (i = 0; i < 128; i++)
		TEST(sample(f) == 70);
	TEST(set(PNP_COMMAND, "2,1,0,0") > 0);
	TEST(sample(f) == 50);
	TEST(set(PNP_COMMAND, "2,1,1,0") > 0);
	TEST(sample(f) == 70);
	f->cooling = true;
	TEST(sample(f) == 50);
	f->cooling = false;
	sensor_test(f);
	TEST(set(PNP_COMMAND, "1,1,0,0") > 0);
	TEST(sample(f) == 70);
	TEST(set(PNP_COMMAND, "3,2,1,20000000") > 0);
	TEST(sample(f) == 50);
	TEST(set(PNP_COMMAND, "3,2,1,1000000") > 0);
	TEST(sample(f) == 70);
	f->fps = 90;
	TEST(sample(f) == 50);
	for (i = 0; i < 30; i++) {
		f->buf++;
		TEST(sample(f) == 50);
	}
	TEST(set(PNP_STATUS, "1,1,0,0") > 0);
	TEST(set(PNP_FORECAST, "0") > 0);
}

static int __init perf_check(void)
{
	struct x6833b_frame f = {
		.pid = current->pid, .tgid = current->tgid, .buf = 7, .ts = 1000000000,
		.period = 14000000, .cpu = 12000000, .budget = 10000000, .fps = 100,
		.vsync = 990000000, .refresh_ns = 10000000,
	};
	int i;

	if (!of_machine_is_compatible("linux,dummy-virt"))
		return -ENODEV;
	TEST(x6833b_test_target("test.app", 1, 45, 120) == 90);
	TEST(x6833b_test_target("test.app", 1, 120, 60) == 60);
	TEST(x6833b_test_target("example", 2, 75, 120) == 90);
	TEST(x6833b_test_target("other", 3, 75, 120) == 75);
	TEST(x6833b_test_target("other", 3, 20, 120) == 30);
	TEST(x6833b_test_target("other", 3, 100, 120) == 90);
	TEST(set(PNP_TIME, "1") > 0);
	TEST(x6833b_test_frame(&f, 50) == 50 && f.budget == 9000000);
	f.budget = 10000000;
	f.ts += 5000000;
	TEST(x6833b_test_frame(&f, 50) == 50 && f.budget == 13000000);
	TEST(set(PNP_TIME, "0") > 0);
	f.budget = 10000000;
	for (i = 0; i < X6833B_HISTORY; i++)
		f.history[i] = 11000000;
	TEST(set(PNP_GBE1, "1") > 0);
	TEST(set(PNP_GBE2, "1") > 0);
	TEST(sample(&f) == 55);
	f.worker = 1;
	f.load = 90;
	TEST(sample(&f) == 60);
	f.cooling = true;
	TEST(sample(&f) == 50);
	f.cooling = false;
	TEST(set(PNP_GBE1, "0") > 0);
	TEST(set(PNP_GBE2, "0") > 0);
	TEST(set(PNP_BOUND, "0") > 0);
	predictions(&f);
	if (failure)
		return -EINVAL;
	pr_notice("PERF-PASS:%d\n", checks);
	return 0;
}
module_init(perf_check);

static void __exit perf_done(void)
{
}
module_exit(perf_done);
MODULE_LICENSE("GPL");
