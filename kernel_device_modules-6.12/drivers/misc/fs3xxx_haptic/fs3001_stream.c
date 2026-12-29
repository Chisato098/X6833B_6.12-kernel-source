// SPDX-License-Identifier: GPL-2.0-only
/* Stock /proc/tiktap_buf transport, with private ring traversal and VMA lifetime. */
#include <linux/i2c.h>
#include <linux/io.h>
#include <linux/kref.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#include "fshaptic3001.h"
#include "fshaptic3001_reg.h"
#include "fs3001_stream.h"

#define FS_STREAM_ORDER 2
#define FS_STREAM_FIRST_MS 100
#define FS_STREAM_STALL_MS 800

struct fs3001_stream {
	struct kref refs;
	struct mutex control;
	struct fs3001 *owner;
	const struct fs3001_stream_ops *ops;
	struct fs3001_stream_slot *slots;
	struct proc_dir_entry *proc;
	struct work_struct work;
	wait_queue_head_t wait;
	atomic_t stop;
	struct pm_qos_request qos;
	int result;
	u64 bytes;
};

/* The stock pathname is a singleton, not a global pointer used by I/O. */
static DEFINE_MUTEX(fs_stream_publish_lock);
static struct fs3001_stream *fs_stream_published;

static void fs_stream_free(struct kref *ref)
{
	struct fs3001_stream *stream = container_of(ref, struct fs3001_stream, refs);

	free_pages((unsigned long)stream->slots, FS_STREAM_ORDER);
	kfree(stream);
}

static bool fs_stream_cancelled(struct fs3001_stream *stream)
{
	return atomic_read(&stream->stop) || READ_ONCE(stream->owner->stopping);
}

static void fs_stream_pause(struct fs3001_stream *stream)
{
	/* Doorbells wake cancellation immediately; producers publish mmap status. */
	wait_event_timeout(stream->wait, fs_stream_cancelled(stream),
			   max_t(unsigned long, 1, msecs_to_jiffies(1)));
}

static int fs_stream_chunk_limit(struct fs3001 *fs)
{
	const struct i2c_adapter_quirks *quirks = fs->i2c->adapter->quirks;
	unsigned int limit = min_t(unsigned int, FS3001_STREAM_PAYLOAD,
				  fs->ram.base_addr >> 2);

	if (quirks && quirks->max_write_len) {
		if (quirks->max_write_len < 2)
			return -EMSGSIZE;
		limit = min_t(unsigned int, limit, quirks->max_write_len - 1);
	}
	return limit ? limit : -EINVAL;
}

static int fs_stream_snapshot(struct fs3001_stream_slot *slot, u8 *payload)
{
	int length = READ_ONCE(slot->length);

	if (length < 1 || length > FS3001_STREAM_PAYLOAD ||
	    READ_ONCE(slot->reg_addr) != FS3001_RTPWDATA) {
		smp_store_release(&slot->status, FS3001_STREAM_INVALID);
		return -EINVAL;
	}
	memcpy(payload, slot->data, length);
	return length;
}

static void fs_stream_work(struct work_struct *work)
{
	struct fs3001_stream *stream = container_of(work, struct fs3001_stream, work);
	struct fs3001 *fs = stream->owner;
	struct fs3001_stream_slot *slot;
	u8 payload[FS3001_STREAM_PAYLOAD];
	unsigned long deadline = jiffies + msecs_to_jiffies(FS_STREAM_FIRST_MS);
	unsigned int index = 0, offset, count;
	bool running, writable;
	bool first = true;
	int result = 0, cleanup, length, limit;
	u8 status;

	/* The driver reference remains until cancellation has drained this work. */
	while (!fs_stream_cancelled(stream)) {
		status = smp_load_acquire(&stream->slots[0].status);
		if (status == FS3001_STREAM_VALID)
			break;
		if (status != FS3001_STREAM_FINISHED && status != FS3001_STREAM_INVALID) {
			result = -EINVAL;
			goto finish;
		}
		if (time_after_eq(jiffies, deadline)) {
			result = -ETIMEDOUT;
			goto finish;
		}
		fs_stream_pause(stream);
	}
	if (fs_stream_cancelled(stream)) {
		result = -ECANCELED;
		goto finish;
	}
	length = fs_stream_snapshot(&stream->slots[0], payload);
	if (length < 0) {
		result = length;
		goto finish;
	}
	mutex_lock(&fs->lock);
	mutex_lock(&fs->rtp_lock);
	if (fs_stream_cancelled(stream)) {
		result = -ECANCELED;
		goto unlock;
	}
	limit = fs_stream_chunk_limit(fs);
	if (limit < 0) {
		result = limit;
		goto unlock;
	}
	cpu_latency_qos_add_request(&stream->qos, fs->Qos_time);
	pm_stay_awake(fs->dev);
	result = stream->ops->start(fs);
	if (result)
		goto stop;
	deadline = jiffies + msecs_to_jiffies(FS_STREAM_STALL_MS);
	while (!fs_stream_cancelled(stream)) {
		slot = &stream->slots[index];
		/* Snapshot the length once. Neither shared pointers nor a later length
		 * value can control a kernel address, copy, transfer or clearing size.
		 */
		if (!first) {
			status = smp_load_acquire(&slot->status);
			if (status == FS3001_STREAM_FINISHED || status == FS3001_STREAM_INVALID)
				break;
			if (status != FS3001_STREAM_VALID) {
				result = -EINVAL;
				break;
			}
			length = fs_stream_snapshot(slot, payload);
			if (length < 0) {
				result = length;
				break;
			}
		}
		first = false;
		for (offset = 0; offset < length; offset += count) {
			count = min_t(unsigned int, length - offset, limit);
			for (;;) {
				if (fs_stream_cancelled(stream)) {
					result = -ECANCELED;
					goto stop;
				}
				if (time_after_eq(jiffies, deadline)) {
					result = -ETIMEDOUT;
					goto stop;
				}
				result = stream->ops->poll(fs, &running, &writable);
				if (result)
					goto stop;
				if (!running) {
					result = -EIO;
					goto stop;
				}
				if (writable)
					break;
				fs_stream_pause(stream);
			}
			result = stream->ops->write(fs, payload + offset, count);
			if (result)
				goto stop;
			WRITE_ONCE(stream->bytes, stream->bytes + count);
			deadline = jiffies + msecs_to_jiffies(FS_STREAM_STALL_MS);
		}
		memset(slot->data, 0, length);
		WRITE_ONCE(slot->length, 0);
		smp_store_release(&slot->status, FS3001_STREAM_FINISHED);
		index = (index + 1) % FS3001_STREAM_SLOTS;
	}
	if (fs_stream_cancelled(stream))
		result = -ECANCELED;
stop:
	cleanup = stream->ops->stop(fs);
	if (!result)
		result = cleanup;
	pm_relax(fs->dev);
	cpu_latency_qos_remove_request(&stream->qos);
unlock:
	mutex_unlock(&fs->rtp_lock);
	mutex_unlock(&fs->lock);
finish:
	WRITE_ONCE(stream->result, result);
	smp_store_release(&fs->hapstream_stop_flag, true);
	wake_up_all(&stream->wait);
}

static void fs_stream_cancel(struct fs3001_stream *stream)
{
	atomic_set(&stream->stop, 1);
	wake_up_all(&stream->wait);
	cancel_work_sync(&stream->work);
}

static int fs_stream_open(struct inode *inode, struct file *file)
{
	struct fs3001_stream *stream = pde_data(inode);
	int result = -ENODEV;

	mutex_lock(&stream->control);
	if (stream->owner && !READ_ONCE(stream->owner->stopping) &&
	    try_module_get(THIS_MODULE)) {
		kref_get(&stream->refs);
		file->private_data = stream;
		result = nonseekable_open(inode, file);
		if (result) {
			file->private_data = NULL;
			kref_put(&stream->refs, fs_stream_free);
			module_put(THIS_MODULE);
		}
	}
	mutex_unlock(&stream->control);
	return result;
}

static int fs_stream_release(struct inode *inode, struct file *file)
{
	struct fs3001_stream *stream = file->private_data;

	file->private_data = NULL;
	kref_put(&stream->refs, fs_stream_free);
	module_put(THIS_MODULE);
	return 0;
}

static ssize_t fs_stream_write(struct file *file, const char __user *buffer,
			       size_t count, loff_t *position)
{
	struct fs3001_stream *stream = file->private_data;
	struct fs3001 *fs;
	char doorbell[2];
	unsigned long flags;
	unsigned int i;
	int result = 0;

	/* Stock commands are write LENGTHS, not the numeric value of the bytes. */
	if (count != 1 && count != 2)
		return -EINVAL;
	if (copy_from_user(doorbell, buffer, count))
		return -EFAULT;
	mutex_lock(&stream->control);
	fs = stream->owner;
	if (!fs || READ_ONCE(fs->stopping)) {
		result = -ENODEV;
		goto out;
	}
	fs_stream_cancel(stream);
	WRITE_ONCE(stream->bytes, 0);
	down_write(&fs->interface_lock);
	if (count == 1 && !READ_ONCE(fs->hardware_ready)) {
		up_write(&fs->interface_lock);
		result = -EAGAIN;
		goto out;
	}
	spin_lock_irqsave(&fs->producer_lock, flags);
	WRITE_ONCE(fs->hapstream_stop_flag, false);
	spin_unlock_irqrestore(&fs->producer_lock, flags);
	up_write(&fs->interface_lock);
	result = stream->ops->prepare(fs);
	if (result || count == 2)
		goto idle;
	/* SRAM/FIFO geometry is owned only after the validated real RAM loader. */
	if (!fs->ram_init) {
		result = -EAGAIN;
		goto idle;
	}
	result = fs_stream_chunk_limit(fs);
	if (result < 0)
		goto idle;
	for (i = 0; i < FS3001_STREAM_SLOTS; i++)
		smp_store_release(&stream->slots[i].status, FS3001_STREAM_INVALID);
	WRITE_ONCE(stream->result, -EINPROGRESS);
	atomic_set(&stream->stop, 0);
	queue_work(fs->work_queue, &stream->work);
	result = 0;
	goto out;
idle:
	WRITE_ONCE(stream->result, result);
	smp_store_release(&fs->hapstream_stop_flag, true);
out:
	mutex_unlock(&stream->control);
	return result ? result : count;
}

static ssize_t fs_stream_read(struct file *file, char __user *buffer,
			      size_t count, loff_t *position)
{
	struct fs3001_stream *stream = file->private_data;
	char state[96];
	int length;
	bool active;

	mutex_lock(&stream->control);
	active = stream->owner && !smp_load_acquire(&stream->owner->hapstream_stop_flag);
	length = scnprintf(state, sizeof(state), "result=%d bytes=%llu active=%u\n",
			   READ_ONCE(stream->result), READ_ONCE(stream->bytes),
			   active);
	mutex_unlock(&stream->control);
	return simple_read_from_buffer(buffer, count, position, state, length);
}

static void fs_stream_vma_open(struct vm_area_struct *vma)
{
	struct fs3001_stream *stream = vma->vm_private_data;

	__module_get(THIS_MODULE);
	kref_get(&stream->refs);
}

static void fs_stream_vma_close(struct vm_area_struct *vma)
{
	struct fs3001_stream *stream = vma->vm_private_data;

	kref_put(&stream->refs, fs_stream_free);
	module_put(THIS_MODULE);
}

static const struct vm_operations_struct fs_stream_vm_ops = {
	.open = fs_stream_vma_open, .close = fs_stream_vma_close,
};

static int fs_stream_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct fs3001_stream *stream = file->private_data;
	int result;

	if (vma->vm_pgoff || vma->vm_end - vma->vm_start != FS3001_STREAM_BYTES ||
	    !(vma->vm_flags & VM_SHARED) || !(vma->vm_flags & VM_READ) ||
	    !(vma->vm_flags & VM_WRITE) || vma->vm_flags & VM_EXEC)
		return -EINVAL;
	mutex_lock(&stream->control);
	if (!stream->owner || READ_ONCE(stream->owner->stopping)) {
		result = -ENODEV;
		goto out;
	}
	vm_flags_clear(vma, VM_MAYEXEC);
	vm_flags_set(vma, VM_DONTEXPAND | VM_DONTDUMP);
	result = remap_pfn_range(vma, vma->vm_start,
				virt_to_phys(stream->slots) >> PAGE_SHIFT,
				FS3001_STREAM_BYTES, vma->vm_page_prot);
	if (!result) {
		vma->vm_private_data = stream;
		vma->vm_ops = &fs_stream_vm_ops;
		fs_stream_vma_open(vma);
	}
out:
	mutex_unlock(&stream->control);
	return result;
}

static const struct proc_ops fs_stream_proc_ops = {
	.proc_open = fs_stream_open, .proc_release = fs_stream_release,
	.proc_read = fs_stream_read, .proc_write = fs_stream_write, .proc_mmap = fs_stream_mmap,
	/* Stock's ioctl only printed and returned success for any request. No
	 * implemented ioctl exists to port: let procfs reject it with ENOTTY.
	 */
};

int fs3001_stream_register(struct fs3001 *fs, const struct fs3001_stream_ops *ops)
{
	struct fs3001_stream *stream;
	unsigned int i;
	int result = 0;

	static_assert(sizeof(struct fs3001_stream_slot) == 1024);
	static_assert(offsetof(struct fs3001_stream_slot, reg_addr) == 20);
	static_assert(offsetof(struct fs3001_stream_slot, data) == 21);
	static_assert((PAGE_SIZE << FS_STREAM_ORDER) == FS3001_STREAM_BYTES);
	if (!ops || !ops->prepare || !ops->start || !ops->poll || !ops->write || !ops->stop)
		return -EINVAL;
	stream = kzalloc(sizeof(*stream), GFP_KERNEL);
	if (!stream)
		return -ENOMEM;
	stream->slots = (void *)__get_free_pages(GFP_KERNEL | __GFP_ZERO, FS_STREAM_ORDER);
	if (!stream->slots) {
		kfree(stream);
		return -ENOMEM;
	}
	kref_init(&stream->refs);
	mutex_init(&stream->control);
	init_waitqueue_head(&stream->wait);
	INIT_WORK(&stream->work, fs_stream_work);
	atomic_set(&stream->stop, 1);
	stream->owner = fs;
	stream->ops = ops;
	for (i = 0; i < FS3001_STREAM_SLOTS; i++) {
		stream->slots[i].status = FS3001_STREAM_INVALID;
		stream->slots[i].bit = i;
		stream->slots[i].reg_addr = FS3001_RTPWDATA;
	}
	mutex_lock(&fs_stream_publish_lock);
	if (fs_stream_published) {
		result = -EBUSY;
		goto out;
	}
	stream->proc = proc_create_data(FS_HAPSTREAM_NAME, 0666, NULL,
				       &fs_stream_proc_ops, stream);
	if (!stream->proc) {
		result = -ENOMEM;
		goto out;
	}
	fs_stream_published = stream;
	fs->stream = stream;
out:
	mutex_unlock(&fs_stream_publish_lock);
	if (result)
		kref_put(&stream->refs, fs_stream_free);
	return result;
}

void fs3001_stream_unregister(struct fs3001 *fs)
{
	struct fs3001_stream *stream = fs->stream;

	if (!stream)
		return;
	atomic_set(&stream->stop, 1);
	wake_up_all(&stream->wait);
	mutex_lock(&fs_stream_publish_lock);
	/* Never hold control while procfs drains a callback waiting for it. */
	proc_remove(stream->proc);
	if (fs_stream_published == stream)
		fs_stream_published = NULL;
	mutex_unlock(&fs_stream_publish_lock);
	mutex_lock(&stream->control);
	fs_stream_cancel(stream);
	stream->owner = NULL;
	fs->stream = NULL;
	mutex_unlock(&stream->control);
	/* Mapped VMAs own separate ring/module references, independent of fs. */
	kref_put(&stream->refs, fs_stream_free);
}
