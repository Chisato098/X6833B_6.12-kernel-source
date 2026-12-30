// SPDX-License-Identifier: GPL-2.0-only
/* Actual mtk_charger_intf.c plus the real framework export, RAM suppliers only.
 * No physical PMIC, charger or protection provider is registered by this test.
 */
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <linux/mfd/mt6397/core.h>
#include "mtk_charger.h"
#include "mtk_charger_ovp.h"

static unsigned int cases, failures, writes, reads, hardware = 0xffff;
static int write_error, read_error;
static bool ignore_write;
static struct mt6397_chip chip;
static struct platform_device *pmic, *owner, *unsupported;
static struct power_supply *psy;
static struct mtk_charger info;
static struct regmap *map;
#define CHECK(x) do { cases++; if (!(x)) { failures++; pr_err("REMAINING17-OVP FAIL line=%d %s\n", __LINE__, #x); } } while (0)

static int ram_read(void *data, unsigned int reg, unsigned int *value)
{
	reads++;
	if (reg != MTK_OVP_MT6357_ADDR) return -ERANGE;
	if (read_error) return read_error;
	*value = hardware;
	return 0;
}
static int ram_write(void *data, unsigned int reg, unsigned int value)
{
	writes++;
	if (reg != MTK_OVP_MT6357_ADDR) return -ERANGE;
	if (write_error) return write_error;
	if (!ignore_write) hardware = value;
	return 0;
}
static const struct regmap_config ram_config = { .name = "remaining17-ovp-ram",
	.reg_bits = 16, .val_bits = 16, .reg_stride = 2, .max_register = MTK_OVP_MT6357_ADDR,
	.reg_read = ram_read, .reg_write = ram_write, .cache_type = REGCACHE_RBTREE };
static int supplier_probe(struct platform_device *pdev)
{
	chip.dev = &pdev->dev; chip.chip_id = MT6357_CHIP_ID;
	platform_set_drvdata(pdev, &chip);
	pm_runtime_no_callbacks(&pdev->dev); pm_runtime_set_active(&pdev->dev); pm_runtime_enable(&pdev->dev);
	return 0;
}
static void supplier_remove(struct platform_device *pdev) { pm_runtime_disable(&pdev->dev); }
static const struct of_device_id supplier_match[] = { { .compatible = "x6833b,ovp-ram-pmic" }, { } };
static struct platform_driver supplier = { .probe = supplier_probe, .remove = supplier_remove,
	.driver = { .name = "remaining17-ovp-ram", .of_match_table = supplier_match } };
static enum power_supply_property properties[] = { POWER_SUPPLY_PROP_ONLINE };
static int psy_get(struct power_supply *supply, enum power_supply_property property,
		   union power_supply_propval *value)
{ return -EOPNOTSUPP; }
static const struct power_supply_desc descriptor = { .name = "mtk-master-charger",
	.type = POWER_SUPPLY_TYPE_USB, .properties = properties, .num_properties = ARRAY_SIZE(properties),
	.get_property = psy_get };

static struct platform_device *create(const char *name, const char *path)
{
	struct platform_device *pdev;
	struct device_node *node = of_find_node_by_path(path);
	int ret;
	if (!node) return ERR_PTR(-ENOENT);
	pdev = platform_device_alloc(name, PLATFORM_DEVID_NONE);
	if (!pdev) { of_node_put(node); return ERR_PTR(-ENOMEM); }
	pdev->dev.of_node = node;
	ret = platform_device_add(pdev);
	/* platform_device_release owns of_node after successful add or put. */
	if (ret) { platform_device_put(pdev); return ERR_PTR(ret); }
	return pdev;
}
static void cleanup(void)
{
	if (psy) power_supply_unregister(psy);
	if (map) regmap_exit(map);
	if (unsupported) platform_device_unregister(unsupported);
	if (owner) platform_device_unregister(owner);
	if (pmic) platform_device_unregister(pmic);
	platform_driver_unregister(&supplier);
}
static void reset_ram(unsigned int initial)
{
	hardware = initial; writes = reads = 0; write_error = read_error = 0; ignore_write = false;
	CHECK(!regcache_drop_region(map, 0, MTK_OVP_MT6357_ADDR));
}
static int __init test_init(void)
{
	struct power_supply_config config = { .drv_data = &info };
	struct device_node *marker;
	const char *model;
	unsigned int before, value;
	int ret;
	if (of_property_read_string(of_root, "model", &model) || strcmp(model, "linux,dummy-virt")) return -EPERM;
	marker = of_find_node_by_path("/remaining17-fixture"); if (!marker) return -EPERM;
	of_node_put(marker);
	ret = platform_driver_register(&supplier); if (ret) return ret;
	pmic = create("remaining17-ovp-ram", "/remaining17-fixture/ovp-pmic");
	if (IS_ERR(pmic)) { ret = PTR_ERR(pmic); pmic = NULL; goto fail; }
	if (!pmic->dev.driver) { ret = -ENODEV; goto fail; }
	map = regmap_init(&pmic->dev, NULL, NULL, &ram_config);
	if (IS_ERR(map)) { ret = PTR_ERR(map); map = NULL; goto fail; }
	chip.regmap = map;
	owner = create("remaining17-ovp-owner", "/remaining17-fixture/ovp-owner");
	if (IS_ERR(owner)) { ret = PTR_ERR(owner); owner = NULL; goto fail; }
	unsupported = create("remaining17-ovp-unsupported", "/remaining17-fixture/ovp-unsupported-owner");
	if (IS_ERR(unsupported)) { ret = PTR_ERR(unsupported); unsupported = NULL; goto fail; }
	info.pdev = owner;
	info.data.max_charger_voltage_setting = 6500000;
	info.data.vbus_sw_ovp_voltage = 15000000;
	info.data.max_charger_voltage = 6500000;
	CHECK(disable_hw_ovp(NULL, 0) == -EINVAL);
	CHECK(disable_hw_ovp(&info, 2) == -EINVAL);
	reset_ram(0xffff);
	CHECK(!disable_hw_ovp(&info, 0));
	CHECK(hardware == (0xffff & ~MTK_OVP_MT6357_MASK) && writes == 1 && reads == 2);
	CHECK(!disable_hw_ovp(&info, 1)); CHECK(hardware == 0xffff);
	chip.chip_id = MT6366_CHIP_ID;
	before = writes; CHECK(disable_hw_ovp(&info, 0) == -EOPNOTSUPP && writes == before);
	chip.chip_id = MT6357_CHIP_ID;
	info.pdev = unsupported;
	CHECK(disable_hw_ovp(&info, 0) == -EOPNOTSUPP && writes == before);
	info.pdev = owner;
	CHECK(mtk_chg_enable_vbus_ovp(false) == -ENODEV);
	psy = power_supply_register(&owner->dev, &descriptor, &config);
	if (IS_ERR(psy)) { ret = PTR_ERR(psy); psy = NULL; goto fail; }
	reset_ram(0xffff);
	CHECK(!mtk_chg_enable_vbus_ovp(false)); CHECK(info.data.max_charger_voltage == 15000000);
	CHECK(!mtk_chg_enable_vbus_ovp(true)); CHECK(info.data.max_charger_voltage == 6500000);
	reset_ram(0xffff); read_error = -EREMOTEIO;
	CHECK(mtk_chg_enable_vbus_ovp(false) == -EREMOTEIO);
	CHECK(info.data.max_charger_voltage == 6500000);
	reset_ram(0xffff); write_error = -EIO;
	CHECK(mtk_chg_enable_vbus_ovp(false) == -EIO);
	CHECK(info.data.max_charger_voltage == 6500000 && hardware == 0xffff);
	reset_ram(0xffff); ignore_write = true;
	CHECK(mtk_chg_enable_vbus_ovp(false) == -EIO);
	CHECK(info.data.max_charger_voltage == 6500000 && hardware == 0xffff);
	/* A successful cache-only write is NOT hardware evidence. */
	reset_ram(0xffff); CHECK(!regmap_read(map, MTK_OVP_MT6357_ADDR, &value));
	regcache_cache_only(map, true);
	CHECK(mtk_chg_enable_vbus_ovp(false) == -EIO);
	regcache_cache_only(map, false);
	CHECK(info.data.max_charger_voltage == 6500000 && hardware == 0xffff);
	info.pdev = unsupported;
	before = writes; CHECK(mtk_chg_enable_vbus_ovp(false) == -EOPNOTSUPP && writes == before);
	CHECK(info.data.max_charger_voltage == 6500000);
	info.pdev = owner;
	power_supply_unregister(psy); psy = NULL;
	CHECK(mtk_chg_enable_vbus_ovp(false) == -ENODEV);
	pr_info("REMAINING17-OVP cases=%u result=%u\n", cases, failures);
	ret = failures ? -EINVAL : 0;
	if (!ret) return 0;
fail:
	cleanup(); return ret;
}
static void __exit test_exit(void) { cleanup(); }
module_init(test_init);
module_exit(test_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Guarded real framework/OVP implementation tests with owned RAM-only suppliers");
