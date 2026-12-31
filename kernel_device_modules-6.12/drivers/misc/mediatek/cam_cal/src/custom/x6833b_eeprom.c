// SPDX-License-Identifier: GPL-2.0-only
/* X6833B ISP6S raw calibration reads. The board uses separate I2C clients
 * for the two EEPROMs. Never redirect a client to another sensor's address.
 */
#include <linux/fs.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include "cam_cal.h"
#include "cam_cal_define.h"
#include "eeprom_i2c_common_driver.h"

struct cam_slot {
	const char *name;
	const char *class_name;
	unsigned int address;
	unsigned int size;
	struct i2c_client *client;
	struct class *class;
	int major;
};

static struct cam_slot slots[] = {
	{ "camera_eeprom0", "camera_eepromdrv0", 0x50, SZ_16K },
	{ "camera_eeprom1", "camera_eepromdrv1", 0x51, SZ_8K },
};
static DEFINE_MUTEX(cal_lock);

struct cal_file {
	struct cam_slot *slot;
	struct i2c_client *client;
	u32 sensor;
};

static int cal_open(struct inode *inode, struct file *file)
{
	struct cal_file *cal;
	struct cam_slot *slot;

	if (iminor(inode) >= ARRAY_SIZE(slots))
		return -ENODEV;
	slot = &slots[iminor(inode)];
	guard(mutex)(&cal_lock);
	if (!slot->client || slot->major != imajor(inode))
		return -ENODEV;
	cal = kzalloc(sizeof(*cal), GFP_KERNEL);
	if (!cal)
		return -ENOMEM;
	cal->slot = slot;
	cal->client = slot->client;
	get_device(&cal->client->dev);
	file->private_data = cal;
	return 0;
}

static int cal_release(struct inode *inode, struct file *file)
{
	struct cal_file *cal = file->private_data;

	put_device(&cal->client->dev);
	kfree(cal);
	return 0;
}

static long cal_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct cal_file *cal = file->private_data;
	struct CAM_CAL_SENSOR_INFO info;

	if (cmd != CAM_CALIOC_S_SENSOR_INFO)
		return -ENOTTY;
	if (copy_from_user(&info, (void __user *)arg, sizeof(info)))
		return -EFAULT;
	guard(mutex)(&cal_lock);
	cal->sensor = 0;
	if (cal->client != cal->slot->client)
		return -ENODEV;
	if (cal->slot == &slots[0]) {
		if (info.sensor_id != 0x566442) /* OV64B40 */
			return -ENODEV;
	} else if (info.sensor_id != 0x1631 && info.sensor_id != 0x1634) {
		return -ENODEV;
	}
	cal->sensor = info.sensor_id;
	return 0;
}

static loff_t cal_seek(struct file *file, loff_t off, int whence)
{
	struct cal_file *cal = file->private_data;

	return fixed_size_llseek(file, off, whence, cal->slot->size);
}

static ssize_t cal_read(struct file *file, char __user *buf, size_t size, loff_t *pos)
{
	struct cal_file *cal = file->private_data;
	unsigned int limit = cal->slot->size;
	u8 *data __free(kfree) = NULL;

	if (*pos < 0 || *pos > limit || size > limit - *pos)
		return -EINVAL;
	if (!size)
		return 0;
	data = kmalloc(size, GFP_KERNEL);
	if (!data)
		return -ENOMEM;
	scoped_guard(mutex, &cal_lock) {
		if (!cal->sensor || cal->client != cal->slot->client)
			return -ENODEV;
		if (Common_read_region(cal->client, *pos, data, size) != size)
			return -EIO;
	}
	if (copy_to_user(buf, data, size))
		return -EFAULT;
	*pos += size;
	return size;
}

static const struct file_operations cal_ops = {
	.owner = THIS_MODULE,
	.open = cal_open,
	.release = cal_release,
	.llseek = cal_seek,
	.read = cal_read,
	.unlocked_ioctl = cal_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

static int cal_probe(struct i2c_client *client)
{
	struct cam_slot *slot;
	struct device *dev;
	int i, ret;

	if (!of_device_is_compatible(of_root, "mediatek,MT6789") ||
	    of_property_match_string(of_root, "model-external-name", "Infinix X6833B") != 0)
		return -ENODEV;
	for (i = 0; i < ARRAY_SIZE(slots); i++)
		if (of_node_name_eq(client->dev.of_node, slots[i].name))
			break;
	if (i == ARRAY_SIZE(slots) || client->addr != slots[i].address)
		return -ENODEV;
	slot = &slots[i];
	guard(mutex)(&cal_lock);
	if (slot->client)
		return -EBUSY;
	slot->class = class_create(slot->class_name);
	if (IS_ERR(slot->class))
		return PTR_ERR(slot->class);
	ret = __register_chrdev(0, i, 1, slot->name, &cal_ops);
	if (ret < 0)
		goto destroy;
	slot->major = ret;
	dev = device_create(slot->class, NULL, MKDEV(slot->major, i), NULL, "%s", slot->name);
	if (IS_ERR(dev)) {
		ret = PTR_ERR(dev);
		__unregister_chrdev(slot->major, i, 1, slot->name);
		goto destroy;
	}
	slot->client = client;
	i2c_set_clientdata(client, slot);
	return 0;
destroy:
	class_destroy(slot->class);
	return ret;
}

static void cal_remove(struct i2c_client *client)
{
	struct cam_slot *slot = i2c_get_clientdata(client);
	int i = slot - slots;

	guard(mutex)(&cal_lock);
	slot->client = NULL;
	device_destroy(slot->class, MKDEV(slot->major, i));
	__unregister_chrdev(slot->major, i, 1, slot->name);
	class_destroy(slot->class);
}

static const struct of_device_id cal_match[] = {
	{ .compatible = "mediatek,camera_eeprom" }, {}
};
MODULE_DEVICE_TABLE(of, cal_match);
static struct i2c_driver x6833b_cal = {
	.driver = { .name = "mediatek,camera_eeprom", .of_match_table = cal_match },
	.probe = cal_probe,
	.remove = cal_remove,
};
module_i2c_driver(x6833b_cal);
MODULE_DESCRIPTION("X6833B OV64B40 and HI163x raw EEPROM reader");
MODULE_LICENSE("GPL");
