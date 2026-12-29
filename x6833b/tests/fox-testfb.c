// SPDX-License-Identifier: GPL-2.0-only
/* RAM-only OrangeFox display fixture. Refuses non-QEMU device trees. */
#include <linux/fb.h>
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>

#define WIDTH 720
#define HEIGHT 1600
#define BYTES (WIDTH * HEIGHT * 4)
static void *pixels;

static long display_ioctl(struct file *fp, unsigned int cmd, unsigned long arg)
{
	const struct fb_var_screeninfo vi = {
		.xres = WIDTH, .yres = HEIGHT,
		.xres_virtual = WIDTH, .yres_virtual = HEIGHT,
		.bits_per_pixel = 32,
		.red = { 0, 8, 0 }, .green = { 8, 8, 0 },
		.blue = { 16, 8, 0 }, .transp = { 24, 8, 0 },
	};
	const struct fb_fix_screeninfo fi = {
		.id = "QEMU-test-RAM", .smem_len = BYTES,
		.line_length = WIDTH * 4, .visual = FB_VISUAL_TRUECOLOR,
	};

	switch (cmd) {
	case FBIOGET_VSCREENINFO:
		return copy_to_user((void __user *)arg, &vi, sizeof(vi)) ? -EFAULT : 0;
	case FBIOGET_FSCREENINFO:
		return copy_to_user((void __user *)arg, &fi, sizeof(fi)) ? -EFAULT : 0;
	case FBIOBLANK:
		return 0;
	default:
		return -ENOTTY;
	}
}

static int display_map(struct file *fp, struct vm_area_struct *vma)
{
	if (vma->vm_pgoff || vma->vm_end - vma->vm_start != PAGE_ALIGN(BYTES))
		return -EINVAL;
	return remap_vmalloc_range(vma, pixels, 0);
}

static ssize_t display_read(struct file *fp, char __user *buf, size_t len, loff_t *pos)
{
	return simple_read_from_buffer(buf, len, pos, pixels, BYTES);
}

static const struct file_operations fbops_test = {
	.owner = THIS_MODULE, .mmap = display_map,
	.read = display_read, .unlocked_ioctl = display_ioctl,
};
static struct miscdevice fb_test = {
	.minor = MISC_DYNAMIC_MINOR, .name = "fox_testfb",
	.fops = &fbops_test, .mode = 0600,
};

static int __init start_display(void)
{
	struct device_node *root;
	const char *model;
	int ret;

	root = of_find_node_by_path("/");
	ret = !root || of_property_read_string(root, "model", &model) ||
	      strcmp(model, "linux,dummy-virt");
	of_node_put(root);
	if (ret)
		return -ENODEV;
	pixels = vmalloc_user(PAGE_ALIGN(BYTES));
	if (!pixels)
		return -ENOMEM;
	ret = misc_register(&fb_test);
	if (ret)
		vfree(pixels);
	return ret;
}
static void __exit stop_display(void)
{
	misc_deregister(&fb_test);
	vfree(pixels);
}
module_init(start_display);
module_exit(stop_display);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("QEMU-only RAM framebuffer for OrangeFox integration tests");
