// SPDX-License-Identifier: GPL-2.0-only
/* Disposable guest only: tests the actual 6.12 iterator API, not SCP hardware. */
#include <linux/mm.h>
#include <linux/mman.h>
#include <linux/module.h>
#include <linux/uaccess.h>
#include "scp_audio_iter.h"

static unsigned int cases;
module_param(cases, uint, 0444);

static int test_vectors(void)
{
	unsigned char storage[34], a[16], b[16];
	char *ring = (char *)storage + 1;
	struct iov_iter iter;
	struct kvec vec[2];
	size_t size, off, count, split, j;
	int direction, ret;

	for (direction = 0; direction < 2; direction++)
	for (size = 1; size <= 16; size++)
	for (off = 0; off < size; off++)
	for (count = 0; count <= size; count++)
	for (split = 0; split <= count; split++) {
		memset(storage, 0x5a, sizeof(storage));
		memset(a, 0, sizeof(a));
		memset(b, 0, sizeof(b));
		for (j = 0; j < count; j++) {
			unsigned char value = j + 1;

			if (direction)
				ring[(off + j) % size] = value;
			else if (j < split)
				a[j] = value;
			else
				b[j - split] = value;
		}
		vec[0] = (struct kvec) { a, split };
		vec[1] = (struct kvec) { b, count - split };
		iov_iter_kvec(&iter, direction ? ITER_DEST : ITER_SOURCE,
			      vec, ARRAY_SIZE(vec), count);
		ret = scp_audio_copy_iter(ring, size, off, &iter, count,
					 !direction);
		if (ret || iov_iter_count(&iter) || storage[0] != 0x5a ||
		    storage[size + 1] != 0x5a)
			return -EINVAL;
		for (j = 0; j < count; j++) {
			unsigned char value = direction ?
				(j < split ? a[j] : b[j - split]) :
				ring[(off + j) % size];

			if (value != j + 1)
				return -EINVAL;
		}
		cases++;
	}
	return 0;
}

static int test_faults(void)
{
	unsigned char ring[32] = {}, data[8] = {};
	unsigned long area;
	struct iov_iter iter;
	int direction, ret = 0;
	size_t off;

	/* Eight accessible user bytes followed by a genuinely unmapped page. */
	area = vm_mmap(NULL, 0, 2 * PAGE_SIZE, PROT_READ | PROT_WRITE,
		       MAP_PRIVATE | MAP_ANONYMOUS, 0);
	if (IS_ERR_VALUE(area))
		return (long)area;
	if (vm_munmap(area + PAGE_SIZE, PAGE_SIZE)) {
		vm_munmap(area, 2 * PAGE_SIZE);
		return -EINVAL;
	}
	if (copy_to_user((void __user *)(area + PAGE_SIZE - 8), data, 8)) {
		ret = -EFAULT;
		goto out;
	}
	for (direction = 0; direction < 2; direction++)
	for (off = 0; off < sizeof(ring); off++) {
		iov_iter_ubuf(&iter, direction ? ITER_DEST : ITER_SOURCE,
			      (void __user *)(area + PAGE_SIZE - 8), 16);
		ret = scp_audio_copy_iter((char *)ring, sizeof(ring), off,
					 &iter, 16, !direction);
		if (ret != -EFAULT || iov_iter_count(&iter) != 16 ||
		    iter.iov_offset) {
			ret = -EINVAL;
			goto out;
		}
		cases++;
	}
	ret = 0;
out:
	vm_munmap(area, PAGE_SIZE);
	return ret;
}

static int __init scp_iter_test_init(void)
{
	char data[32] = {};
	struct kvec vec = { data, 16 };
	struct iov_iter iter;
	int ret;

	iov_iter_kvec(&iter, ITER_SOURCE, &vec, 1, 16);
	if (scp_audio_copy_iter(NULL, 16, 0, &iter, 1, true) != -EINVAL ||
	    scp_audio_copy_iter(data, 0, 0, &iter, 0, true) != -EINVAL ||
	    scp_audio_copy_iter(data, 16, 16, &iter, 1, true) != -EINVAL ||
	    scp_audio_copy_iter(data, 16, 0, &iter, 17, true) != -EINVAL ||
	    scp_audio_copy_iter(data, 32, 0, &iter, 17, true) != -EFAULT ||
	    iov_iter_count(&iter) != 16)
		return -EINVAL;
	cases += 5;
	ret = test_vectors();
	if (!ret)
		ret = test_faults();
	pr_info("SCP-ITER cases=%u result=%d\n", cases, ret);
	return ret;
}

static void __exit scp_iter_test_exit(void)
{
}

module_init(scp_iter_test_init);
module_exit(scp_iter_test_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("QEMU-only SCP audio iterator regression test");
