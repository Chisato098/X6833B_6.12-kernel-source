// SPDX-License-Identifier: GPL-2.0-only
/* Actual FS3001 RAM loader with real kernel I2C APIs and a RAM-only adapter. */
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/slab.h>

/* Retain both source files' real implementations without registering a driver. */
#pragma push_macro("module_init")
#pragma push_macro("module_exit")
#undef module_init
#undef module_exit
#define module_init(fn)
#define module_exit(fn)
#define FSERROR foursemi_FSERROR
#define FSREAD foursemi_FSREAD
#define FSWRITE foursemi_FSWRITE
#include "fshaptic.c"
#undef FSERROR
#undef FSREAD
#undef FSWRITE
#pragma pop_macro("module_init")
#pragma pop_macro("module_exit")
#include "fshaptic3001.c"
#include "fs3001_stream.c"
#include "fs3001_ff.c"

static struct i2c_adapter adapter;
static struct i2c_adapter_quirks quirks = { .max_write_len = 17 };
static u8 regs[256], ram[FS3001_RAM_LIMIT];
static unsigned int ram_address, transactions, payload_bytes, largest;
static unsigned int cases, failures, fault;
static int fail_reg = -1;
module_param(cases, uint, 0444);
module_param(failures, uint, 0444);

#define CHECK(expr) do { \
	cases++; \
	if (!(expr)) { \
		failures++; \
		pr_err("FS3001-RAM FAIL line=%d expr=%s\n", __LINE__, #expr); \
	} \
} while (0)

static int smbus(struct i2c_adapter *adap, u16 addr, unsigned short flags,
		 char rw, u8 command, int size, union i2c_smbus_data *data)
{
	transactions++;
	if (command == fail_reg)
		return -EREMOTEIO;
	if (size != I2C_SMBUS_BYTE_DATA)
		return -EOPNOTSUPP;
	if (rw == I2C_SMBUS_READ) {
		if (command == FS3001_RAMRDATA) {
			if (ram_address >= sizeof(ram))
				return -EOVERFLOW;
			data->byte = ram[ram_address++];
			if (fault == 3)
				data->byte ^= 1;
		} else {
			data->byte = regs[command];
		}
	} else {
		regs[command] = data->byte;
		if (command == FS3001_RAMADDR_H || command == FS3001_RAMADDR_L)
			ram_address = (regs[FS3001_RAMADDR_H] & 0xf) * 256 + regs[FS3001_RAMADDR_L];
	}
	return 0;
}

static int transfer(struct i2c_adapter *adap, struct i2c_msg *msgs, int count)
{
	unsigned int i;

	transactions++;
	if (count != 1 || msgs[0].flags & I2C_M_RD || msgs[0].len < 2 ||
	    msgs[0].buf[0] != FS3001_RAMWDATA)
		return -EOPNOTSUPP;
	if (fault == 1)
		return 0; /* Genuine short transfer, not a successful write. */
	if (fault == 2)
		return -EREMOTEIO;
	largest = max_t(unsigned int, largest, msgs[0].len);
	for (i = 1; i < msgs[0].len; i++) {
		if (ram_address >= sizeof(ram))
			return -EOVERFLOW;
		ram[ram_address++] = msgs[0].buf[i];
		payload_bytes++;
	}
	return 1;
}

static u32 functionality(struct i2c_adapter *adap)
{
	return I2C_FUNC_I2C | I2C_FUNC_SMBUS_BYTE_DATA;
}

static const struct i2c_algorithm algorithm = {
	.master_xfer = transfer, .smbus_xfer = smbus, .functionality = functionality,
};

static void make_image(struct fs3001_container *image, unsigned int base, unsigned int payload)
{
	unsigned int i, checksum = 0;

	image->len = payload + FS3001_RAM_HEADER;
	image->data[2] = base >> 8;
	image->data[3] = base;
	/* Synthetic address-test bytes only, not firmware or a waveform. */
	for (i = 0; i < payload; i++)
		image->data[i + FS3001_RAM_HEADER] = (i * 37 + 11) & 0xff;
	for (i = 2; i < image->len; i++)
		checksum = (checksum + image->data[i]) & 0xffff;
	image->data[0] = checksum >> 8;
	image->data[1] = checksum;
}

static void reset_state(struct fs3001 *fs)
{
	memset(regs, 0, sizeof(regs));
	memset(ram, 0, sizeof(ram));
	transactions = payload_bytes = largest = ram_address = fault = 0;
	fail_reg = -1;
	fs->vib_stop_flag = false;
	fs->ram_init = 0;
	fs->ram.len = 0;
	quirks.max_write_len = 17;
}

static int __init fs3001_ram_test_init(void)
{
	struct device_node *marker;
	struct i2c_client *client;
	struct fs3001 *fs;
	struct fs3001_container *image;
	const char *model;
	unsigned int size, i;
	int ret;
	int failed_registers[] = { FS3001_OPCTRL, FS3001_STATUS, FS3001_RAMACC,
		FS3001_WFSBASE_H, FS3001_WFSBASE_L, FS3001_RTPFIFOAE_H,
		FS3001_RTPFIFOAE_L, FS3001_RTPFIFOAF_H, FS3001_RTPFIFOAF_L,
		FS3001_RAMADDR_H, FS3001_RAMADDR_L, FS3001_RAMRDATA };

	/* Reference registration functions for compile checking; never call them. */
	(void)foursemi_i2c_init;
	(void)foursemi_i2c_exit;
	marker = of_find_node_by_path("/fs3001-ram-fixture");
	if (!marker)
		return -ENODEV;
	of_node_put(marker);
	if (of_property_read_string(of_root, "model", &model) || strcmp(model, "linux,dummy-virt"))
		return -ENODEV;
	fs = kzalloc(sizeof(*fs), GFP_KERNEL);
	image = kzalloc(sizeof(*image) + 4101, GFP_KERNEL);
	if (!fs || !image) {
		ret = -ENOMEM;
		goto out;
	}
	strscpy(adapter.name, "fs3001-ram-only", sizeof(adapter.name));
	adapter.owner = THIS_MODULE;
	adapter.algo = &algorithm;
	adapter.quirks = &quirks;
	ret = i2c_add_adapter(&adapter);
	if (ret)
		goto out;
	client = i2c_new_dummy_device(&adapter, 0x5a);
	if (IS_ERR(client)) {
		ret = PTR_ERR(client);
		goto del_adapter;
	}
	fs->i2c = client;
	fs->dev = &client->dev;
	mutex_init(&fs->lock);
	fs->hapstream_stop_flag = true;
	for (size = 0; size <= 4; size++) {
		reset_state(fs);
		image->len = size;
		CHECK(fs3001_container_update(fs, image) == -EINVAL);
		CHECK(transactions == 0);
	}
	for (size = 1; size <= 300; size++) {
		reset_state(fs);
		make_image(image, 0x400, size);
		CHECK(fs3001_container_update(fs, image) == 0);
		CHECK(fs->ram_init == 1 && fs->ram.len == image->len);
		CHECK(payload_bytes == size && largest <= quirks.max_write_len);
		CHECK(!memcmp(ram + 0x400, image->data + FS3001_RAM_HEADER, size));
		CHECK(!(regs[FS3001_RAMACC] & 3));
	}
	for (i = 0; i < ARRAY_SIZE(failed_registers); i++) {
		reset_state(fs);
		make_image(image, 0x400, 40);
		fail_reg = failed_registers[i];
		CHECK(fs3001_container_update(fs, image) == -EREMOTEIO);
		CHECK(fs->ram_init == 0 && fs->ram.len == 0);
		CHECK(fs->ram_update_flag == -EREMOTEIO);
		fail_reg = -1;
		CHECK(fs3001_container_update(fs, image) == 0);
	}
	for (i = 1; i <= 3; i++) {
		reset_state(fs);
		make_image(image, 0x400, 40);
		fault = i;
		CHECK(fs3001_container_update(fs, image) == (i == 2 ? -EREMOTEIO : -EIO));
		CHECK(fs->ram_init == 0 && fs->ram.len == 0);
		CHECK(!(regs[FS3001_RAMACC] & 3));
	}
	reset_state(fs);
	make_image(image, 0x400, 40);
	image->data[0] ^= 1;
	CHECK(fs3001_container_update(fs, image) == -EBADMSG);
	CHECK(transactions == 0);
	reset_state(fs);
	make_image(image, 0xfff, 2);
	CHECK(fs3001_container_update(fs, image) == -EINVAL);
	CHECK(transactions == 0);
	reset_state(fs);
	make_image(image, 0x400, 40);
	quirks.max_write_len = 1;
	CHECK(fs3001_container_update(fs, image) == -EMSGSIZE);
	CHECK(transactions == 0);
	CHECK(fs3001_ram_update(fs) == -EAGAIN);
	reset_state(fs);
	make_image(image, 0x400, 40);
	fs->stopping = true;
	CHECK(fs3001_container_update(fs, image) == -ENODEV);
	CHECK(transactions == 0);
	fs->stopping = false;
	pr_info("FS3001-RAM cases=%u failures=%u\n", cases, failures);
	ret = failures ? -EINVAL : 0;
	i2c_unregister_device(client);
del_adapter:
	i2c_del_adapter(&adapter);
out:
	kfree(image);
	kfree(fs);
	return ret;
}

static void __exit fs3001_ram_test_exit(void) { }
module_init(fs3001_ram_test_init);
module_exit(fs3001_ram_test_exit);
