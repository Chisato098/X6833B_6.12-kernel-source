// SPDX-License-Identifier: GPL-2.0-only
/* Test-only codec peer for a diskless QEMU virt VM. No hardware operations. */
#include <linux/module.h>
#include <linux/of_platform.h>
#include "mtk_vcu.h"

static struct platform_device *test_device;

static int receive(void *data, unsigned int len, void *priv)
{
	u8 *reply = data;
	unsigned int i;

	if (priv != test_device || (len != 64 && len != 80))
		return -EINVAL;
	for (i = 0; i < len; i++)
		if (reply[i] != (0xc3 ^ i))
			return -EINVAL;
	/* Confirm copyback all the way through the last byte of either ABI. */
	reply[len - 1] = 0x39;
	return 0;
}

static int send(const char *val, const struct kernel_param *kp)
{
	u8 payload[64];
	unsigned int i, len, n, id;
	int ret;

	if (!test_device || kstrtouint(val, 10, &n) || n < 1 || n > 6)
		return -EINVAL;
	id = (n - 1) % 3 + 1;
	len = n > 3 ? 7 : sizeof(payload);
	for (i = 0; i < len; i++)
		payload[i] = 0x10 * id + i;
	ret = vcu_ipi_register(test_device, id, receive, "lab", test_device);
	if (ret)
		return ret;
	return vcu_ipi_send(test_device, id, payload, len, test_device);
}

static const struct kernel_param_ops send_ops = { .set = send };
module_param_cb(send, &send_ops, NULL, 0200);

static int __init start_peer(void)
{
	struct device_node *node;

	if (!of_machine_is_compatible("linux,dummy-virt"))
		return -ENODEV;
	node = of_find_node_by_path("/vcu-test");
	if (node && of_property_read_bool(node, "x6833b,lab-ipi") &&
	    of_device_is_compatible(node, "mediatek-vcu"))
		test_device = of_find_device_by_node(node);
	of_node_put(node);
	return test_device ? 0 : -ENODEV;
}

/* IPI registration lives until the disposable guest powers off. */
module_init(start_peer);
MODULE_LICENSE("GPL");
