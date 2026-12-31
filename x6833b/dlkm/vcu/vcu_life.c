// SPDX-License-Identifier: GPL-2.0-only
/* Diskless virt only. V753 lifecycle exercise; no GCE execution or MMIO.
 * The daemon sees a separate misc device. The regular guest mtk-vcu.ko
 * still processes the daemon handshake, shared memory, VB2 and every IPI.
 */
#include <linux/file.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/of_platform.h>
#include <linux/overflow.h>
#include <linux/unaligned.h>
#include <linux/vmalloc.h>
#include "mtk_vcodec_mem.h"
#include "mtk_vcu.h"

#define RAM_SLOTS 5
#define RAM_BASE 0x34000000UL
#define REG_SELECTOR 0x17020000UL
#define SERVICE_SIZE 0x75000UL

struct life_file {
	struct file *file;
	void *regs;
	struct page *scratch[RAM_SLOTS];
};

static struct platform_device *device;
static atomic_t files, allocs, frees, maps, vb2_maps, reg_maps, unexpected;
static const struct file_operations *transport;
static DEFINE_MUTEX(file_lock);
static struct life_file peers[3]; /* daemon, decoder, encoder */

static struct life_file *lookup(struct file *file)
{
	lockdep_assert_held(&file_lock);
	for (int i = 0; i < ARRAY_SIZE(peers); i++)
		if (peers[i].file == file)
			return &peers[i];
	return NULL;
}

static int life_open(struct inode *inode, struct file *file)
{
	struct life_file *ctx;
	int ret;

	if (strcmp(current->comm, "v3avpud") && strcmp(current->comm, "vdec_srv") &&
	    strcmp(current->comm, "venc_srv"))
		return -ENODEV;
	guard(mutex)(&file_lock);
	ctx = lookup(NULL);
	if (!ctx)
		return -EBUSY;
	ret = transport->open(inode, file);
	if (ret)
		return ret;
	ctx->file = file;
	atomic_inc(&files);
	return 0;
}

static int life_close(struct inode *inode, struct file *file)
{
	struct life_file *ctx;

	guard(mutex)(&file_lock);
	ctx = lookup(file);
	if (!ctx)
		return -ENODEV;
	for (int i = 0; i < RAM_SLOTS; i++) {
		if (ctx->scratch[i]) {
			put_page(ctx->scratch[i]);
			atomic_inc(&unexpected);
		}
	}
	vfree(ctx->regs);
	memset(ctx, 0, sizeof(*ctx));
	atomic_dec(&files);
	return transport->release(inode, file);
}

/* Tokens have meaning only inside this file's scratch array. No physical
 * address, kernel pointer or page frame number crosses the boundary.
 */
static long scratch_ioctl(struct file *file, unsigned int cmd, void __user *arg)
{
	struct life_file *ctx;
	struct mem_obj m;
	unsigned int i;

	if (copy_from_user(&m, arg, sizeof(m)))
		return -EFAULT;
	guard(mutex)(&file_lock);
	ctx = lookup(file);
	if (!ctx)
		return -ENODEV;
	if (cmd == VCU_PA_ALLOCATION) {
		for (i = 0; i < RAM_SLOTS && ctx->scratch[i]; i++)
			;
		if (i == RAM_SLOTS)
			return -ENOSPC;
		ctx->scratch[i] = alloc_page(GFP_KERNEL | __GFP_ZERO);
		if (!ctx->scratch[i])
			return -ENOMEM;
		m.iova = 0;
		m.va = i + 1;
		m.pa = RAM_BASE + i * PAGE_SIZE;
		if (copy_to_user(arg, &m, sizeof(m))) {
			put_page(ctx->scratch[i]);
			ctx->scratch[i] = NULL;
			return -EFAULT;
		}
		atomic_inc(&allocs);
		return 0;
	}
	if (!m.va || m.va > RAM_SLOTS)
		return -EINVAL;
	i = m.va - 1;
	if (!ctx->scratch[i] || m.pa != RAM_BASE + i * PAGE_SIZE || page_mapped(ctx->scratch[i]))
		return -EINVAL;
	put_page(ctx->scratch[i]);
	ctx->scratch[i] = NULL;
	atomic_inc(&frees);
	return 0;
}

static long life_native(struct file *file, unsigned int cmd, unsigned long arg)
{
	/* The real compat handler forwards shared-layout requests here. */
	switch (cmd) {
	case 0x40587600:
	case 0xc058760a:
	case VCU_GET_LOG_OBJECT:
	case VCU_SET_MMAP_TYPE:
		return transport->unlocked_ioctl(file, cmd, arg);
	default:
		atomic_inc(&unexpected);
		return -EOPNOTSUPP;
	}
}

static long life_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	switch (cmd) {
	case VCU_PA_ALLOCATION:
	case VCU_PA_FREE:
		return scratch_ioctl(file, cmd, compat_ptr(arg));
	case 0x40587600: /* V753 SET_OBJECT80 */
	case 0xc058760a: /* V753 GET_OBJECT80 */
	case VCU_GET_LOG_OBJECT:
	case VCU_MVA_ALLOCATION:
	case VCU_MVA_FREE:
	case VCU_SET_MMAP_TYPE:
		return transport->compat_ioctl(file, cmd, arg);
	default:
		atomic_inc(&unexpected);
		return -EOPNOTSUPP;
	}
}

static int life_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct life_file *ctx;
	struct mtk_vcu_queue *q = file->private_data;
	unsigned long off, len = vma->vm_end - vma->vm_start;
	int ret = -EINVAL;

	if (check_shl_overflow(vma->vm_pgoff, PAGE_SHIFT, &off) ||
	    !(vma->vm_flags & VM_SHARED) || vma->vm_flags & VM_EXEC)
		return -EINVAL;
	if ((off == 0x80000000 || off == 0x88000000) && len == SERVICE_SIZE && !q->map_buf_type)
		return transport->mmap(file, vma);
	guard(mutex)(&file_lock);
	ctx = lookup(file);
	if (!ctx)
		return -ENODEV;
	if (off >= RAM_BASE && off < RAM_BASE + RAM_SLOTS * PAGE_SIZE && len == PAGE_SIZE) {
		struct page *page = ctx->scratch[(off - RAM_BASE) / PAGE_SIZE];

		if (!page || page_mapped(page))
			return -EINVAL;
		ret = vm_insert_page(vma, vma->vm_start, page);
		if (!ret)
			atomic_inc(&maps);
	} else if (off == REG_SELECTOR && len == 3 * PAGE_SIZE && !q->map_buf_type) {
		if (ctx->regs)
			return -EBUSY;
		ctx->regs = vmalloc_user(len);
		if (!ctx->regs)
			return -ENOMEM;
		ret = remap_vmalloc_range(vma, ctx->regs, 0);
		if (!ret)
			atomic_inc(&reg_maps);
	} else if (q->map_buf_type == 2 && len == PAGE_SIZE) {
		guard(mutex)(&q->mmap_lock);
		for (unsigned int i = 0; i < q->num_buffers; i++) {
			struct mtk_vcu_mem *b = &q->bufs[i];

			if (b->iova != off || b->dbuf || !b->mem_priv || PAGE_ALIGN(b->size) != len)
				continue;
			vma->vm_pgoff = 0;
			ret = q->mem_ops->mmap(b->mem_priv, vma);
			if (!ret)
				atomic_inc(&vb2_maps);
			break;
		}
	}
	if (ret)
		atomic_inc(&unexpected);
	return ret;
}

static const struct file_operations life_ops = {
	.owner = THIS_MODULE, .open = life_open, .release = life_close,
	.unlocked_ioctl = life_native, .compat_ioctl = life_ioctl, .mmap = life_mmap,
};

static struct miscdevice test = {
	.minor = MISC_DYNAMIC_MINOR, .name = "vcu-life", .fops = &life_ops,
};

struct life_step {
	u32 command;
	u8 size, reply_size;
};

static const struct life_step steps[] = {
	{ 0xa000, 24, 32 }, { 0xa005, 64, 32 }, { 0xa004, 16, 32 }, { 0xa003, 16, 32 },
	{ 0x1000, 16, 24 }, { 0x1003, 8, 16 },
};

static struct {
	const struct life_step *step;
	pid_t daemon;
	u32 instance, cookie, callbacks;
	bool enc, accepted, done;
} exchange;
static DEFINE_MUTEX(reply_lock);

static int reply(void *data, unsigned int len, void *priv)
{
	const struct life_step *step;
	u32 msg[8] = {};
	u32 status, cookie, instance, extent, end;
	void *base;

	guard(mutex)(&reply_lock);
	step = exchange.step;
	if (priv != &exchange || !step || current->tgid != exchange.daemon ||
	    !data || len < sizeof(u32) || len > sizeof(msg) || exchange.done)
		goto bad;
	memcpy(msg, data, len);
	status = exchange.enc ? 1 : 2;
	cookie = exchange.enc ? 2 : 4;
	if (msg[status] || msg[cookie] != exchange.cookie || msg[cookie + 1])
		goto bad;
	if (msg[0] == (exchange.enc ? 0x3006 : 0xc009)) {
		if (step->command & 0xfff || len != step->reply_size || exchange.accepted)
			goto bad;
		exchange.callbacks++;
		exchange.accepted = msg[cookie + 2] == (exchange.enc ? 13 : 1);
		put_unaligned_le32(exchange.accepted ? 0 : U32_MAX, (u8 *)data + status * 4);
		return 1; /* codec selection callback, not an ACK */
	}
	if (msg[0] != step->command + 0x1000 || len != step->reply_size || !exchange.accepted)
		goto bad;
	if (!(step->command & 0xfff)) {
		instance = msg[cookie + 2];
		extent = exchange.enc ? 0x950 : 0x3648;
		if (!instance || check_add_overflow(instance, extent - 1, &end))
			goto bad;
		base = vcu_mapping_dm_addr(device, instance);
		if (!base || vcu_mapping_dm_addr(device, end) != (u8 *)base + extent - 1)
			goto bad;
		exchange.instance = instance;
	}
	exchange.done = true;
	return 0;
bad:
	atomic_inc(&unexpected);
	return -EPROTO;
}

static int run_step(unsigned int i)
{
	const struct life_step *step = &steps[i];
	bool enc = i >= 4;
	u32 id = enc ? IPI_VENC_COMMON : IPI_VDEC_COMMON;
	u32 msg[16] = { step->command };
	int ret;

	ret = vcu_ipi_register(device, id, reply, "v753-test", &exchange);
	if (ret)
		return ret;
	mutex_lock(&reply_lock);
	exchange.step = step;
	exchange.done = false;
	exchange.enc = enc;
	if (!enc)
		msg[1] = 51;
	if (!(step->command & 0xfff)) {
		exchange.instance = 0;
		exchange.callbacks = 0;
		exchange.accepted = false;
		exchange.cookie = 51 + enc;
		msg[enc ? 2 : 4] = exchange.cookie;
	} else {
		msg[enc ? 1 : 2] = exchange.instance;
		if (step->command == 0xa005) {
			msg[3] = 6;
			msg[4] = 2;
		}
	}
	mutex_unlock(&reply_lock);
	ret = vcu_ipi_send(device, id, msg, step->size, &exchange);
	mutex_lock(&reply_lock);
	exchange.step = NULL;
	if (!ret && (!exchange.done || !exchange.instance || atomic_read(&unexpected)))
		ret = -EPROTO;
	if (!ret)
		pr_info("LIFE_ACK:cmd=%x bytes=%u callbacks=%u\n", step->command,
			step->reply_size, exchange.callbacks);
	mutex_unlock(&reply_lock);
	return ret;
}

static int cycle(const char *val, const struct kernel_param *kp)
{
	static unsigned int previous;
	struct task_struct *task;
	unsigned int n;
	int ret;

	if (!device || kstrtouint(val, 10, &n) || n != previous + 1 || n > 2 ||
	    vcu_compare_version(device, MTK_VCU_IPI_VERSION) >= 0 || atomic_read(&files) != 1)
		return -EINVAL;
	vcu_get_task(&task, 0);
	if (!task || task->tgid == exchange.daemon) {
		vcu_put_task();
		return -ESRCH;
	}
	exchange.daemon = task->tgid;
	vcu_put_task();
	for (unsigned int i = 0; i < ARRAY_SIZE(steps); i++) {
		ret = run_step(i);
		if (ret)
			return ret;
	}
	previous = n;
	return 0;
}

static int counts(char *buf, const struct kernel_param *kp)
{
	return sysfs_emit(buf, "%d %d %d %d %d %d %d\n", atomic_read(&files), atomic_read(&allocs),
		atomic_read(&frees), atomic_read(&maps), atomic_read(&vb2_maps), atomic_read(&reg_maps),
		atomic_read(&unexpected));
}

static const struct kernel_param_ops life_param = { .get = counts, .set = cycle };
module_param_cb(lifecycle, &life_param, NULL, 0600);

static int __init life_init(void)
{
	struct device_node *node;
	struct file *source;
	struct mtk_vcu_queue *q;
	int ret = -ENODEV;

	if (!of_machine_is_compatible("linux,dummy-virt") || PAGE_SIZE != 4096)
		return -ENODEV;
	node = of_find_node_by_path("/vcu-test");
	if (node && of_property_read_bool(node, "x6833b,lab-ipi") &&
	    of_device_is_compatible(node, "mediatek-vcu"))
		device = of_find_device_by_node(node);
	of_node_put(node);
	if (!device)
		return -ENODEV;
	/* init supplies an open /dev/vcu-test on fd 3. The direct dependency
	 * on mtk-vcu pins its callbacks for this entire diskless guest.
	 */
	source = fget(3);
	if (source) {
		q = source->private_data;
		if (S_ISCHR(file_inode(source)->i_mode) && source->f_op->owner &&
		    !strcmp(module_name(source->f_op->owner), "mtk_vcu") && q &&
		    q->vcu && q->vcu == platform_get_drvdata(device)) {
			transport = source->f_op;
			ret = misc_register(&test);
		}
		fput(source);
	}
	if (ret)
		put_device(&device->dev);
	return ret;
}

module_init(life_init);
MODULE_LICENSE("GPL");
