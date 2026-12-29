// SPDX-License-Identifier: GPL-2.0
/* Copyright (C) 2019 MediaTek Inc. */
/* Bounded shared-memory logger. Mapping/reservation and firmware/IPI ownership
 * belong to the parent; the logger never maps a supplied physical address.
 */
#include <linux/io.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/overflow.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include <linux/soc/mediatek/mtk_tinysys_ipi.h>

#include "gpueb_ipi.h"
#include "gpueb_logger.h"
#include "gpueb_reserved_mem.h"
#include "gpueb_plat_service.h"

#define GPUEB_LOG_INFO_OFFSET sizeof(struct log_ctrl_s)
#define GPUEB_LOG_DATA_OFFSET ALIGN(GPUEB_LOG_INFO_OFFSET + sizeof(struct buffer_info_s), 4)
#define GPUEB_LOG_TOTAL (GPUEB_LOG_DATA_OFFSET + DRAM_BUF_LEN)
#define GPUEB_LOG_POLL_MS 20

struct gpueb_logger_owner {
	struct delayed_work poll;
	u64 generation;
	struct device *device;
};

struct gpueb_log_reader {
	u64 generation;
};

static DEFINE_MUTEX(gpueb_logger_mutex);
static DEFINE_MUTEX(gpueb_log_enable_mutex);
static DEFINE_MUTEX(gpueb_log_device_mutex);
static DECLARE_WAIT_QUEUE_HEAD(gpueb_log_wait);
static struct gpueb_logger_owner *gpueb_log_owner;
static struct log_ctrl_s __iomem *gpueb_log_ctl;
static struct buffer_info_s __iomem *gpueb_buf_info;
static u64 gpueb_log_generation;
static bool gpueb_log_device_registered;

unsigned int r_pos_debug;
unsigned int log_ctl_debug;

/* All geometry and cursor reads are single snapshots under logger_mutex.
 * Firmware may write the shared fields, but never controls a kernel pointer.
 */
static int gpueb_log_cursors(u32 *read, u32 *write)
{
	if (!gpueb_log_owner)
		return -ENODEV;
	if (readl(&gpueb_log_ctl->base) != PLT_LOG_ENABLE ||
	    readl(&gpueb_log_ctl->size) != sizeof(*gpueb_log_ctl) ||
	    readl(&gpueb_log_ctl->info_ofs) != GPUEB_LOG_INFO_OFFSET ||
	    readl(&gpueb_log_ctl->buff_ofs) != GPUEB_LOG_DATA_OFFSET ||
	    readl(&gpueb_log_ctl->buff_size) != DRAM_BUF_LEN)
		return -EIO;
	*read = readl(&gpueb_buf_info->r_pos);
	*write = readl(&gpueb_buf_info->w_pos);
	if (*read >= DRAM_BUF_LEN || *write >= DRAM_BUF_LEN)
		return -EIO;
	return 0;
}

static unsigned int gpueb_log_poll_locked(u64 generation)
{
	u32 read, write;
	int result;

	if (!gpueb_log_owner || (generation && generation != gpueb_log_owner->generation))
		return EPOLLERR | EPOLLHUP;
	result = gpueb_log_cursors(&read, &write);
	if (result)
		return EPOLLERR;
	return read != write ? EPOLLIN | EPOLLRDNORM : 0;
}

static void gpueb_log_poll_work(struct work_struct *work)
{
	struct gpueb_logger_owner *owner = container_of(to_delayed_work(work),
						      struct gpueb_logger_owner, poll);
	unsigned int events;

	mutex_lock(&gpueb_logger_mutex);
	if (gpueb_log_owner == owner) {
		events = gpueb_log_poll_locked(owner->generation);
		if (events)
			wake_up_interruptible_poll(&gpueb_log_wait, events);
		/* The established firmware ABI has no logger-arrival interrupt. Polling
		 * the cursors gives poll(2) a real wake source, drained by devres below.
		 */
		if (waitqueue_active(&gpueb_log_wait))
			schedule_delayed_work(&owner->poll, msecs_to_jiffies(GPUEB_LOG_POLL_MS));
	}
	mutex_unlock(&gpueb_logger_mutex);
}

static void gpueb_logger_release(void *context)
{
	struct gpueb_logger_owner *owner = context;

	/* Also wait for any sleeping enable IPI before retiring its mapping. */
	mutex_lock(&gpueb_log_enable_mutex);
	mutex_lock(&gpueb_logger_mutex);
	if (gpueb_log_owner == owner) {
		gpueb_log_owner = NULL;
		gpueb_log_ctl = NULL;
		gpueb_buf_info = NULL;
	}
	mutex_unlock(&gpueb_logger_mutex);
	cancel_delayed_work_sync(&owner->poll);
	wake_up_interruptible_poll(&gpueb_log_wait, EPOLLERR | EPOLLHUP);
	mutex_unlock(&gpueb_log_enable_mutex);
}

static int gpueb_log_enable_set(unsigned int enable)
{
	/* The platform channel is four32-bit words. The inherited12-byte struct
	 * was sent as16bytes, reading beyond its initialized stack storage.
	 */
	u32 message[4] = { PLT_LOG_ENABLE, enable, 0, 0 };
	u32 read, write;
	int channel, result;

	if (enable > 1)
		return -EINVAL;
	mutex_lock(&gpueb_log_enable_mutex);
	mutex_lock(&gpueb_logger_mutex);
	result = gpueb_log_cursors(&read, &write);
	mutex_unlock(&gpueb_logger_mutex);
	if (result)
		goto out;
	channel = gpueb_get_send_PIN_ID_by_name("IPI_ID_PLATFORM");
	if (channel < 0) {
		result = channel == -1 ? -ENODEV : channel;
		goto out;
	}
	result = mtk_ipi_send_compl(&gpueb_ipidev, channel, 0, message,
				    ARRAY_SIZE(message), 2000);
	if (result != IPI_ACTION_DONE) {
		/* These are vendor transport status codes, not Linux errno values. */
		result = result == IPI_PIN_BUSY || result == IPI_COMPL_TIMEOUT ? -ETIMEDOUT : -EIO;
		goto out;
	}
	mutex_lock(&gpueb_logger_mutex);
	writel(enable, &gpueb_log_ctl->enable);
	mutex_unlock(&gpueb_logger_mutex);
out:
	mutex_unlock(&gpueb_log_enable_mutex);
	return result;
}

static ssize_t gpueb_mobile_log_show(struct device *dev,
				    struct device_attribute *attr, char *buffer)
{
	u32 read, write;
	int result;

	mutex_lock(&gpueb_logger_mutex);
	result = gpueb_log_cursors(&read, &write);
	if (!result)
		result = sysfs_emit(buffer, "[GPUEB] mobile log is %s\n",
			readl(&gpueb_log_ctl->enable) ? "enabled" : "disabled");
	mutex_unlock(&gpueb_logger_mutex);
	return result;
}

static ssize_t gpueb_mobile_log_store(struct device *dev,
				     struct device_attribute *attr, const char *buffer, size_t count)
{
	unsigned int enable;
	int result = kstrtouint(buffer, 0, &enable);

	if (!result)
		result = gpueb_log_enable_set(enable);
	return result ? result : count;
}
DEVICE_ATTR_RW(gpueb_mobile_log);

static ssize_t gpueb_log_read_generation(char __user *destination, size_t length, u64 generation)
{
	u8 snapshot[512];
	u32 read, write, available;
	size_t copied = 0, count, accepted;
	int result;

	if (!length)
		return 0;
	mutex_lock(&gpueb_logger_mutex);
	if (generation && (!gpueb_log_owner || generation != gpueb_log_owner->generation)) {
		result = -ENODEV;
		goto out;
	}
	result = gpueb_log_cursors(&read, &write);
	if (result)
		goto out;
	WRITE_ONCE(r_pos_debug, read);
	WRITE_ONCE(log_ctl_debug, GPUEB_LOG_DATA_OFFSET);
	/* Preserve the existing contiguous-to-ring-end read contract. A following
	 * read can consume the wrapped prefix, with no firmware-pointer traversal.
	 */
	available = read > write ? DRAM_BUF_LEN - read : write - read;
	length = min_t(size_t, length, available);
	while (copied < length) {
		count = min_t(size_t, sizeof(snapshot), length - copied);
		memcpy_fromio(snapshot, (u8 __iomem *)gpueb_log_ctl + GPUEB_LOG_DATA_OFFSET + read, count);
		accepted = count - copy_to_user(destination + copied, snapshot, count);
		read = (read + accepted) % DRAM_BUF_LEN;
		copied += accepted;
		/* Only bytes actually copied may release ring capacity to firmware. */
		writel(read, &gpueb_buf_info->r_pos);
		if (accepted != count) {
			result = -EFAULT;
			goto out;
		}
	}
	result = 0;
out:
	mutex_unlock(&gpueb_logger_mutex);
	return copied ? copied : result;
}

ssize_t gpueb_log_read(char __user *destination, size_t length)
{
	return gpueb_log_read_generation(destination, length, 0);
}

ssize_t gpueb_log_if_read(struct file *file, char __user *data, size_t length, loff_t *position)
{
	struct gpueb_log_reader *reader = file->private_data;

	return reader ? gpueb_log_read_generation(data, length, reader->generation) : -ENODEV;
}

int gpueb_log_if_open(struct inode *inode, struct file *file)
{
	struct gpueb_log_reader *reader;
	int result;

	reader = kzalloc(sizeof(*reader), GFP_KERNEL);
	if (!reader)
		return -ENOMEM;
	mutex_lock(&gpueb_logger_mutex);
	if (!gpueb_log_owner)
		result = -ENODEV;
	else {
		reader->generation = gpueb_log_owner->generation;
		result = nonseekable_open(inode, file);
		if (!result)
			file->private_data = reader;
	}
	mutex_unlock(&gpueb_logger_mutex);
	if (result)
		kfree(reader);
	return result;
}

int gpueb_log_if_release(struct inode *inode, struct file *file)
{
	kfree(file->private_data);
	file->private_data = NULL;
	return 0;
}

unsigned int gpueb_log_poll(void)
{
	unsigned int events;

	mutex_lock(&gpueb_logger_mutex);
	events = gpueb_log_poll_locked(0);
	mutex_unlock(&gpueb_logger_mutex);
	return events;
}

unsigned int gpueb_log_if_poll(struct file *file, poll_table *wait)
{
	struct gpueb_log_reader *reader = file->private_data;
	unsigned int events;

	if (!(file->f_mode & FMODE_READ))
		return 0;
	poll_wait(file, &gpueb_log_wait, wait);
	mutex_lock(&gpueb_logger_mutex);
	events = reader ? gpueb_log_poll_locked(reader->generation) : EPOLLERR | EPOLLHUP;
	if (!events && gpueb_log_owner && waitqueue_active(&gpueb_log_wait))
		schedule_delayed_work(&gpueb_log_owner->poll, msecs_to_jiffies(GPUEB_LOG_POLL_MS));
	mutex_unlock(&gpueb_logger_mutex);
	return events;
}

static const struct file_operations gpueb_log_file_ops = {
	.owner = THIS_MODULE,
	.read = gpueb_log_if_read,
	.open = gpueb_log_if_open,
	.release = gpueb_log_if_release,
	.poll = gpueb_log_if_poll,
};

static struct miscdevice gpueb_log_device = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "gpueb",
	.fops = &gpueb_log_file_ops,
};

static void gpueb_remove_log_device(void *context)
{
	mutex_lock(&gpueb_log_device_mutex);
	device_remove_file(gpueb_log_device.this_device, &dev_attr_gpueb_mobile_log);
	misc_deregister(&gpueb_log_device);
	gpueb_log_device_registered = false;
	mutex_unlock(&gpueb_log_device_mutex);
}

int gpueb_logger_register_device(struct platform_device *pdev)
{
	int result;

	if (!pdev)
		return -EINVAL;
	mutex_lock(&gpueb_log_device_mutex);
	mutex_lock(&gpueb_logger_mutex);
	result = gpueb_log_owner && gpueb_log_owner->device == &pdev->dev ? 0 : -ENODEV;
	mutex_unlock(&gpueb_logger_mutex);
	if (result)
		goto out;
	if (gpueb_log_device_registered) {
		result = -EBUSY;
		goto out;
	}
	result = misc_register(&gpueb_log_device);
	if (result)
		goto out;
	result = device_create_file(gpueb_log_device.this_device, &dev_attr_gpueb_mobile_log);
	if (result)
		goto deregister;
	result = devm_add_action(&pdev->dev, gpueb_remove_log_device, NULL);
	if (result) {
		device_remove_file(gpueb_log_device.this_device, &dev_attr_gpueb_mobile_log);
		goto deregister;
	}
	gpueb_log_device_registered = true;
	goto out;
deregister:
	misc_deregister(&gpueb_log_device);
out:
	mutex_unlock(&gpueb_log_device_mutex);
	return result;
}

int gpueb_logger_init(struct platform_device *pdev, phys_addr_t start, phys_addr_t limit)
{
	struct gpueb_logger_owner *owner;
	unsigned long end;
	int result;

	static_assert(sizeof(struct log_ctrl_s) == 24);
	static_assert(sizeof(struct buffer_info_s) == 8);
	if (!pdev || !start || start > ULONG_MAX || !IS_ALIGNED(start, 4) ||
	    check_add_overflow((unsigned long)start, (unsigned long)GPUEB_LOG_TOTAL, &end))
		return -EINVAL;
	/* Validate BEFORE changing any shared byte, including an exact-size mapping. */
	if (limit < GPUEB_LOG_TOTAL)
		return -ENOSPC;
	owner = devm_kzalloc(&pdev->dev, sizeof(*owner), GFP_KERNEL);
	if (!owner)
		return -ENOMEM;
	INIT_DELAYED_WORK(&owner->poll, gpueb_log_poll_work);
	mutex_lock(&gpueb_log_enable_mutex);
	mutex_lock(&gpueb_logger_mutex);
	if (gpueb_log_owner) {
		result = -EBUSY;
		goto out;
	}
	/* devm_add_action (without _or_reset) cannot call cleanup recursively under
	 * these locks on failure. No memory is published or written before success.
	 */
	result = devm_add_action(&pdev->dev, gpueb_logger_release, owner);
	if (result)
		goto out;
	owner->generation = ++gpueb_log_generation;
	if (!owner->generation)
		owner->generation = ++gpueb_log_generation;
	owner->device = &pdev->dev;
	gpueb_log_ctl = (void __iomem *)(unsigned long)start;
	gpueb_buf_info = (void __iomem *)((unsigned long)start + GPUEB_LOG_INFO_OFFSET);
	writel(0, &gpueb_log_ctl->enable);
	writel(sizeof(*gpueb_log_ctl), &gpueb_log_ctl->size);
	writel(GPUEB_LOG_INFO_OFFSET, &gpueb_log_ctl->info_ofs);
	writel(GPUEB_LOG_DATA_OFFSET, &gpueb_log_ctl->buff_ofs);
	writel(DRAM_BUF_LEN, &gpueb_log_ctl->buff_size);
	writel(0, &gpueb_buf_info->r_pos);
	writel(0, &gpueb_buf_info->w_pos);
	writel(PLT_LOG_ENABLE, &gpueb_log_ctl->base);
	gpueb_log_owner = owner;
	result = GPUEB_LOG_TOTAL;
out:
	mutex_unlock(&gpueb_logger_mutex);
	mutex_unlock(&gpueb_log_enable_mutex);
	return result;
}
