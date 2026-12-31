// SPDX-License-Identifier: GPL-2.0-only
/* QEMU only: two read-only synthetic EEPROMs, with one short transfer. */
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>

static int cal_xfer(struct i2c_adapter *adap, struct i2c_msg *m, int num)
{
	unsigned int off, i, addr = m[0].addr;

	if (num != 2 || (addr != 0x50 && addr != 0x51) || addr != m[1].addr ||
	    (m[0].flags & I2C_M_RD) || m[0].len != 2 || !(m[1].flags & I2C_M_RD) ||
	    !m[1].len || m[1].len > 1024)
		return -EINVAL;
	off = (m[0].buf[0] << 8) | m[0].buf[1];
	if (off + m[1].len > (addr == 0x50 ? SZ_16K : SZ_8K))
		return -ERANGE;
	if (off == 0x123 && m[1].len == 7)
		return 1;
	for (i = 0; i < m[1].len; i++)
		m[1].buf[i] = addr ^ (off + i) ^ ((off + i) >> 8);
	return 2;
}

static u32 cal_caps(struct i2c_adapter *adap)
{
	return I2C_FUNC_I2C;
}

static const struct i2c_algorithm cal_algo = {
	.master_xfer = cal_xfer,
	.functionality = cal_caps,
};

static int cal_probe(struct platform_device *pdev)
{
	struct i2c_adapter *adap;

	if (!of_device_is_compatible(of_root, "linux,dummy-virt"))
		return -ENODEV;
	adap = devm_kzalloc(&pdev->dev, sizeof(*adap), GFP_KERNEL);
	if (!adap)
		return -ENOMEM;
	strscpy(adap->name, "cal-virt");
	adap->owner = THIS_MODULE;
	adap->algo = &cal_algo;
	adap->dev.parent = &pdev->dev;
	adap->dev.of_node = pdev->dev.of_node;
	platform_set_drvdata(pdev, adap);
	return i2c_add_adapter(adap);
}

static void cal_remove(struct platform_device *pdev)
{
	i2c_del_adapter(platform_get_drvdata(pdev));
}

static const struct of_device_id cal_ids[] = { { .compatible = "x6833b,cal-virt" }, {} };
static struct platform_driver cal_virt = {
	.driver = { .name = "cal-virt", .of_match_table = cal_ids },
	.probe = cal_probe,
	.remove = cal_remove,
};
module_platform_driver(cal_virt);
MODULE_LICENSE("GPL");
