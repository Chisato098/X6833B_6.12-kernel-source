// SPDX-License-Identifier: GPL-2.0-only
/* Actual logger/VFS/devres; only shared memory and IPI outcomes are RAM fixtures. */
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/module.h>
#include <linux/miscdevice.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include <linux/soc/mediatek/mtk_tinysys_ipi.h>

static int ram_ipi_send(struct mtk_ipi_device *device, int channel, int option,
			 void *data, int length, unsigned long timeout);
static int ram_find_channel(char *name);
static struct mtk_ipi_device ram_ipidev;
static int ram_action(struct device *dev, void (*action)(void *), void *data);
static int ram_misc_register(struct miscdevice *device);
static int ram_create_file(struct device *dev, const struct device_attribute *attr);
#pragma push_macro("devm_add_action")
#undef devm_add_action
#define devm_add_action ram_action
#define misc_register ram_misc_register
#define device_create_file ram_create_file
#define mtk_ipi_send_compl ram_ipi_send
#define gpueb_get_send_PIN_ID_by_name ram_find_channel
#define gpueb_ipidev ram_ipidev
#include "gpueb_logger.c"
#undef mtk_ipi_send_compl
#undef gpueb_get_send_PIN_ID_by_name
#undef gpueb_ipidev
#undef devm_add_action
#pragma pop_macro("devm_add_action")
#undef misc_register
#undef device_create_file

static unsigned int cases, failures, ipi_calls, last_enable;
static int ipi_result, ipi_channel = 3;
static bool block_ipi, ipi_entered, detached;
static DECLARE_COMPLETION(ipi_release);
static struct platform_device *ram_device;
static struct work_struct detach_work;
static u8 *ram_buffer;
static unsigned int fail_publication, actions;
static bool detach_requested;
module_param(cases, uint, 0444);
module_param(failures, uint, 0444);
module_param(ipi_calls, uint, 0444);
module_param(last_enable, uint, 0444);
module_param(ipi_result, int, 0644);
module_param(ipi_channel, int, 0644);
module_param(block_ipi, bool, 0644);
module_param(ipi_entered, bool, 0444);
module_param(detached, bool, 0444);

#define CHECK(expr) do { \
	cases++; \
	if (!(expr)) { \
		failures++; \
		pr_err("GPUEB-LOGGER FAIL line=%d expr=%s\n", __LINE__, #expr); \
	} \
} while (0)

static int ram_action(struct device *dev, void (*action)(void *), void *data)
{
	actions++;
	if ((fail_publication == 1 && actions == 1) || (fail_publication == 4 && actions == 2))
		return -ENOMEM;
	return devm_add_action(dev, action, data);
}

static int ram_misc_register(struct miscdevice *device)
{
	return fail_publication == 2 ? -EBUSY : misc_register(device);
}

static int ram_create_file(struct device *dev, const struct device_attribute *attr)
{
	return fail_publication == 3 ? -ENOMEM : device_create_file(dev, attr);
}

static int ram_find_channel(char *name)
{
	CHECK(!strcmp(name, "IPI_ID_PLATFORM"));
	return ipi_channel;
}

static int ram_ipi_send(struct mtk_ipi_device *device, int channel, int option,
			 void *data, int length, unsigned long timeout)
{
	u32 *message = data;

	CHECK(device == &ram_ipidev && channel == 3 && option == 0);
	CHECK(length == 4 && timeout == 2000);
	CHECK(message[0] == PLT_LOG_ENABLE && message[1] <= 1);
	CHECK(!message[2] && !message[3]);
	ipi_calls++;
	last_enable = message[1];
	if (READ_ONCE(block_ipi)) {
		WRITE_ONCE(ipi_entered, true);
		if (!wait_for_completion_timeout(&ipi_release, msecs_to_jiffies(3000)))
			return IPI_COMPL_TIMEOUT;
	}
	return READ_ONCE(ipi_result);
}

static int release_set(const char *value, const struct kernel_param *parameter)
{
	bool request;
	int result = kstrtobool(value, &request);

	if (result || !request)
		return -EINVAL;
	complete_all(&ipi_release);
	return 0;
}
static const struct kernel_param_ops release_ops = { .set = release_set };
module_param_cb(release_ipi, &release_ops, NULL, 0200);

static int ram_probe(struct platform_device *pdev)
{
	int result = gpueb_logger_init(pdev, (unsigned long)ram_buffer, GPUEB_LOG_TOTAL);

	if (result < 0)
		return result;
	CHECK(result == GPUEB_LOG_TOTAL);
	if (!fail_publication)
		CHECK(gpueb_logger_init(pdev, (unsigned long)ram_buffer, GPUEB_LOG_TOTAL) == -EBUSY);
	result = gpueb_logger_register_device(pdev);
	if (!result)
		CHECK(gpueb_logger_register_device(pdev) == -EBUSY);
	return result;
}

static struct platform_driver ram_driver = {
	.probe = ram_probe,
	.driver.name = "gpueb-logger-ram",
};

static int attach(void)
{
	u32 read, write;

	if (ram_device)
		return -EBUSY;
	ram_device = platform_device_register_simple("gpueb-logger-ram", PLATFORM_DEVID_NONE, NULL, 0);
	if (IS_ERR(ram_device)) {
		int result = PTR_ERR(ram_device);

		ram_device = NULL;
		return result;
	}
	if (!ram_device->dev.driver || gpueb_log_cursors(&read, &write)) {
		platform_device_unregister(ram_device);
		ram_device = NULL;
		return -ENODEV;
	}
	detached = false;
	return 0;
}

static void detach_worker(struct work_struct *work)
{
	platform_device_unregister(ram_device);
	ram_device = NULL;
	CHECK(!gpueb_log_owner && !gpueb_log_ctl && !gpueb_buf_info);
	CHECK(!gpueb_log_device_registered);
	WRITE_ONCE(detached, true);
	WRITE_ONCE(detach_requested, false);
}

static int lifecycle_set(const char *value, const struct kernel_param *parameter)
{
	unsigned int request;
	int result = kstrtouint(value, 0, &request);

	if (result || request > 1)
		return -EINVAL;
	if (request)
		return attach();
	if (!ram_device)
		return -ENODEV;
	if (READ_ONCE(detach_requested))
		return -EBUSY;
	/* Do not retain the module-param mutex while removal drains a sleeping
	 * IPI: the separate release fault-control parameter needs that same mutex.
	 */
	WRITE_ONCE(detach_requested, true);
	if (!schedule_work(&detach_work)) {
		WRITE_ONCE(detach_requested, false);
		return -EBUSY;
	}
	return 0;
}
static const struct kernel_param_ops lifecycle_ops = { .set = lifecycle_set };
module_param_cb(attached, &lifecycle_ops, NULL, 0200);

static int cursors_set(const char *value, const struct kernel_param *parameter)
{
	u32 read, write;
	char extra;

	if (!ram_device || sscanf(value, "%u %u %c", &read, &write, &extra) != 2)
		return -EINVAL;
	/* Deliberately allow invalid positions for bounds tests; no hardware exists. */
	writel(read, ram_buffer + GPUEB_LOG_INFO_OFFSET);
	writel(write, ram_buffer + GPUEB_LOG_INFO_OFFSET + 4);
	return 0;
}
static const struct kernel_param_ops cursors_ops = { .set = cursors_set };
module_param_cb(cursors, &cursors_ops, NULL, 0200);

static int cursor_get(char *buffer, const struct kernel_param *parameter)
{
	return scnprintf(buffer, PAGE_SIZE, "%u\n", readl(ram_buffer + GPUEB_LOG_INFO_OFFSET));
}
static const struct kernel_param_ops cursor_ops = { .get = cursor_get };
module_param_cb(read_position, &cursor_ops, NULL, 0444);

static int poll_pending_get(char *buffer, const struct kernel_param *parameter)
{
	bool pending;

	mutex_lock(&gpueb_logger_mutex);
	pending = gpueb_log_owner && delayed_work_pending(&gpueb_log_owner->poll);
	mutex_unlock(&gpueb_logger_mutex);
	return scnprintf(buffer, PAGE_SIZE, "%u\n", pending);
}
static const struct kernel_param_ops poll_pending_ops = { .get = poll_pending_get };
module_param_cb(poll_pending, &poll_pending_ops, NULL, 0444);

static int geometry_set(const char *value, const struct kernel_param *parameter)
{
	unsigned int fault;
	int result = kstrtouint(value, 0, &fault);
	struct log_ctrl_s __iomem *control = (void __iomem *)ram_buffer;

	if (result || fault > 5 || !ram_device)
		return -EINVAL;
	writel(fault == 1 ? 0 : PLT_LOG_ENABLE, &control->base);
	writel(fault == 2 ? U32_MAX : sizeof(*control), &control->size);
	writel(fault == 3 ? U32_MAX : GPUEB_LOG_INFO_OFFSET, &control->info_ofs);
	writel(fault == 4 ? U32_MAX : GPUEB_LOG_DATA_OFFSET, &control->buff_ofs);
	writel(fault == 5 ? U32_MAX : DRAM_BUF_LEN, &control->buff_size);
	return 0;
}
static const struct kernel_param_ops geometry_ops = { .set = geometry_set };
module_param_cb(geometry, &geometry_ops, NULL, 0200);

static int __init gpueb_logger_test_init(void)
{
	static const unsigned int short_sizes[] = { 0, 1, 23, 24, 31, 32, GPUEB_LOG_TOTAL - 1 };
	struct platform_device *unbound;
	struct device_node *marker;
	const char *model;
	unsigned int i;
	int result;

	marker = of_find_node_by_path("/gpueb-logger-fixture");
	if (!marker)
		return -ENODEV;
	of_node_put(marker);
	if (of_property_read_string(of_root, "model", &model) || strcmp(model, "linux,dummy-virt"))
		return -ENODEV;
	INIT_WORK(&detach_work, detach_worker);
	ram_buffer = kvzalloc(GPUEB_LOG_TOTAL + 64, GFP_KERNEL);
	if (!ram_buffer)
		return -ENOMEM;
	memset(ram_buffer, 0xa7, GPUEB_LOG_TOTAL + 64);
	unbound = platform_device_alloc("gpueb-logger-unbound", PLATFORM_DEVID_NONE);
	if (!unbound) {
		result = -ENOMEM;
		goto free;
	}
	CHECK(gpueb_log_read(NULL, 1) == -ENODEV);
	CHECK(gpueb_log_poll() == (EPOLLERR | EPOLLHUP));
	CHECK(gpueb_logger_init(NULL, (unsigned long)ram_buffer, GPUEB_LOG_TOTAL) == -EINVAL);
	CHECK(gpueb_logger_init(unbound, 0, GPUEB_LOG_TOTAL) == -EINVAL);
	CHECK(gpueb_logger_init(unbound, 1, GPUEB_LOG_TOTAL) == -EINVAL);
	CHECK(gpueb_logger_init(unbound, U64_MAX - 3, GPUEB_LOG_TOTAL) == -EINVAL);
	for (i = 0; i < ARRAY_SIZE(short_sizes); i++)
		CHECK(gpueb_logger_init(unbound, (unsigned long)ram_buffer, short_sizes[i]) == -ENOSPC);
	for (i = 0; i < GPUEB_LOG_TOTAL + 64; i++)
		if (ram_buffer[i] != 0xa7) {
			CHECK(false);
			break;
		}
	CHECK(i == GPUEB_LOG_TOTAL + 64);
	platform_device_put(unbound);
	for (i = 0; i < DRAM_BUF_LEN; i++)
		ram_buffer[GPUEB_LOG_DATA_OFFSET + i] = (i * 19U + 11) & 255;
	result = platform_driver_register(&ram_driver);
	if (result)
		goto free;
	for (fail_publication = 1; fail_publication <= 4; fail_publication++) {
		actions = 0;
		unbound = platform_device_register_simple("gpueb-logger-ram", PLATFORM_DEVID_NONE, NULL, 0);
		CHECK(!IS_ERR(unbound));
		if (!IS_ERR(unbound)) {
			CHECK(!unbound->dev.driver && !gpueb_log_owner && !gpueb_log_device_registered);
			CHECK(gpueb_log_read(NULL, 1) == -ENODEV);
			CHECK(!gpueb_log_ctl && !gpueb_buf_info);
			platform_device_unregister(unbound);
		}
	}
	fail_publication = 0;
	actions = 0;
	result = attach();
	if (result) {
		platform_driver_unregister(&ram_driver);
		goto free;
	}
	return 0;
free:
	kvfree(ram_buffer);
	ram_buffer = NULL;
	return result;
}

static void __exit gpueb_logger_test_exit(void)
{
	unsigned int i;

	complete_all(&ipi_release);
	cancel_work_sync(&detach_work);
	if (ram_device)
		platform_device_unregister(ram_device);
	platform_driver_unregister(&ram_driver);
	CHECK(!gpueb_log_owner && !gpueb_log_device_registered);
	for (i = GPUEB_LOG_TOTAL; i < GPUEB_LOG_TOTAL + 64; i++)
		CHECK(ram_buffer[i] == 0xa7);
	kvfree(ram_buffer);
}
module_init(gpueb_logger_test_init);
module_exit(gpueb_logger_test_exit);
MODULE_LICENSE("GPL");
