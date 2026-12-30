// SPDX-License-Identifier: GPL-2.0-only
/* Real FS3001 probe/unwind/remove; only RAM I2C/GPIO/IRQ suppliers exist here. */
#include <linux/gpio/driver.h>
#include <linux/i2c.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/sched/task.h>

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

static unsigned int cases, failures, transactions, gpio_values, gpio_directions;
static int fail_register = -1, irq_error;
static int write_fail_register = -1, control_block_register = -1;
static unsigned int write_fail_budget = UINT_MAX;
static bool write_fail_delivered, control_blocked;
static DECLARE_COMPLETION(control_release);
static bool irq_masked;
static bool primary_error;
static u8 registers[256];
static struct i2c_adapter ram_adapter;
static struct gpio_chip ram_gpio;
static struct irq_domain *ram_domain;
static unsigned int ram_irq;
static bool transport, detached;
static bool competition;
static unsigned int stream_fault, captured, mismatches, starts;
static u8 ram_memory[FS3001_RAM_LIMIT];
static unsigned int ram_pointer;
static struct i2c_adapter_quirks stream_quirks = { .max_write_len = 17 };
static struct i2c_client *live_client;
static struct platform_device *live_parent;
static bool rtp_tests, rtp_model;
static bool ff_tests;
static unsigned int rtp_expected, rtp_fault, f0_polls;
static unsigned int diag_fault;
static bool diag_restore_fault;
static void run_rtp_tests(void);
module_param(cases, uint, 0444);
module_param(failures, uint, 0444);
module_param(transport, bool, 0444);
module_param(rtp_tests, bool, 0444);
module_param(ff_tests, bool, 0444);
module_param(rtp_fault, uint, 0644);
module_param(fail_register, int, 0644);
module_param(write_fail_register, int, 0644);
module_param(control_block_register, int, 0644);
module_param(control_blocked, bool, 0444);

static int control_release_set(const char *value, const struct kernel_param *parameter)
{
	bool release;
	int result = kstrtobool(value, &release);

	if (result || !release)
		return -EINVAL;
	complete(&control_release);
	return 0;
}
static const struct kernel_param_ops control_release_ops = { .set = control_release_set };
module_param_cb(control_release, &control_release_ops, NULL, 0200);
module_param(stream_fault, uint, 0644);
module_param(captured, uint, 0444);
module_param(mismatches, uint, 0444);
module_param(starts, uint, 0444);

static int ff_status_get(char *buffer, const struct kernel_param *parameter)
{
	struct fs3001 *fs;
	unsigned long flags;
	unsigned int i, valid = 0, owned = 0;
	int result;

	if (!live_client)
		return -ENODEV;
	fs = ((struct foursemi *)i2c_get_clientdata(live_client))->fs3001;
	spin_lock_irqsave(&fs->input_dev->event_lock, flags);
	spin_lock(&fs->producer_lock);
	for (i = 0; i < fs->ff_slot_count; i++) {
		valid += fs->ff_slots[i].valid;
		owned += !!fs->input_dev->ff->effect_owners[i];
	}
	result = scnprintf(buffer, PAGE_SIZE,
		"state=%d active=%d generation=%u duration=%d mode=%u waveform=%d "
		"valid=%u owned=%u starts=%u go=%u timer=%u wake=%u error=%d "
		"rtp_error=%d captured=%u mismatches=%u waiting=%u stream_idle=%u "
		"gain=%u ram_ready=%u qos=%u audio=%u audio_timer=%u hardware=%u control=%u\n",
		fs->state, fs->ff_active_id, fs->playback_generation, fs->duration,
		fs->activate_mode, fs->effect_id, valid, owned, READ_ONCE(starts),
		READ_ONCE(registers[FS3001_OPCTRL]), hrtimer_active(&fs->timer),
		fs->wk_lock_flag, READ_ONCE(fs->playback_error),
		READ_ONCE(fs->rtp_update_flag), READ_ONCE(captured), READ_ONCE(mismatches),
		waitqueue_active(&fs->wait_q), READ_ONCE(fs->hapstream_stop_flag),
		READ_ONCE(registers[FS3001_GAINCFG]), READ_ONCE(fs->ram_init), fs->qos_users,
		READ_ONCE(fs->audio_active), hrtimer_active(&fs->haptic_audio.timer),
		READ_ONCE(fs->hardware_ready), READ_ONCE(fs->control_active));
	spin_unlock(&fs->producer_lock);
	spin_unlock_irqrestore(&fs->input_dev->event_lock, flags);
	return result;
}
static const struct kernel_param_ops ff_status_ops = { .get = ff_status_get };
module_param_cb(ff_status, &ff_status_ops, NULL, 0444);

static int ff_sync_get(char *buffer, const struct kernel_param *parameter)
{
	struct fs3001 *fs;

	if (!live_client)
		return -ENODEV;
	fs = ((struct foursemi *)i2c_get_clientdata(live_client))->fs3001;
	flush_workqueue(fs->work_queue);
	return ff_status_get(buffer, parameter);
}
static const struct kernel_param_ops ff_sync_ops = { .get = ff_sync_get };
module_param_cb(ff_sync, &ff_sync_ops, NULL, 0444);

static int load_test_ram_size(unsigned int payload)
{
	struct fs3001_container *image;
	struct fs3001 *fs;
	unsigned int checksum = 0, i;
	int result;

	if (!live_client)
		return -ENODEV;
	fs = ((struct foursemi *)i2c_get_clientdata(live_client))->fs3001;
	if (!payload || payload > FS3001_RAM_LIMIT - 1024)
		return -EINVAL;
	image = kzalloc(sizeof(*image) + payload + 4, GFP_KERNEL);
	if (!image)
		return -ENOMEM;
	/* Address-test bytes only: no real firmware or motor waveform. */
	image->len = payload + 4;
	image->data[2] = 4;
	for (i = 4; i < image->len; i++)
		image->data[i] = i;
	for (i = 2; i < image->len; i++)
		checksum += image->data[i];
	image->data[0] = checksum >> 8;
	image->data[1] = checksum;
	result = fs3001_container_update(fs, image);
	kfree(image);
	return result;
}

static int load_test_ram(void)
{
	return load_test_ram_size(32);
}

static bool reload;
static int reload_set(const char *value, const struct kernel_param *parameter)
{
	bool request;
	int result = kstrtobool(value, &request);

	if (result || !request)
		return -EINVAL;
	result = load_test_ram();
	reload = !result;
	return result;
}
static const struct kernel_param_ops reload_ops = {
	.set = reload_set, .get = param_get_bool,
};
module_param_cb(reload, &reload_ops, &reload, 0644);

static int detach_set(const char *value, const struct kernel_param *parameter)
{
	bool request;
	int result = kstrtobool(value, &request);

	if (result || !request)
		return -EINVAL;
	if (!live_client)
		return -ENODEV;
	foursemi_i2c_remove(live_client);
	i2c_unregister_device(live_client);
	live_client = NULL;
	detached = true;
	return 0;
}
static const struct kernel_param_ops detach_ops = {
	.set = detach_set, .get = param_get_bool,
};
module_param_cb(detach, &detach_ops, &detached, 0644);

static int competition_set(const char *value, const struct kernel_param *parameter)
{
	struct ff_effect effect = { .type = FF_CONSTANT };
	struct fs3001 *fs;
	unsigned long flags;
	u16 gain;
	bool request;
	int result = kstrtobool(value, &request);

	if (result || !request || !live_client)
		return -EINVAL;
	fs = ((struct foursemi *)i2c_get_clientdata(live_client))->fs3001;
	if (READ_ONCE(fs->hapstream_stop_flag))
		return -EAGAIN;
	if (fs3001_haptic_brightness_set(&fs->vib_dev, 1) != -EBUSY ||
	    fs3001_haptics_upload_effect(fs->input_dev, &effect, NULL) != -EBUSY ||
	    fs3001_haptics_erase(fs->input_dev, 0))
		return -EINVAL;
	/* Match the actual input core's atomic callback context. */
	spin_lock_irqsave(&fs->input_dev->event_lock, flags);
	result = fs3001_haptics_playback(fs->input_dev, 0, 1);
	gain = fs->new_gain;
	fs3001_haptics_set_gain(fs->input_dev, gain ^ 0x7fff);
	if (fs->new_gain != gain)
		result = -EINVAL;
	spin_unlock_irqrestore(&fs->input_dev->event_lock, flags);
	if (result != -EBUSY)
		return -EINVAL;
	if (generic_handle_irq_safe(ram_irq))
		return -EINVAL;
	synchronize_irq(ram_irq);
	competition = true;
	return 0;
}

static const struct kernel_param_ops competition_ops = {
	.set = competition_set, .get = param_get_bool,
};
module_param_cb(competition, &competition_ops, &competition, 0644);

#define CHECK(expr) do { \
	cases++; \
	if (!(expr)) { \
		failures++; \
		pr_err("FS3001-LIFE FAIL line=%d expr=%s\n", __LINE__, #expr); \
	} \
} while (0)

static int ram_smbus(struct i2c_adapter *adapter, u16 addr, unsigned short flags,
		     char rw, u8 command, int size, union i2c_smbus_data *data)
{
	transactions++;
	if (primary_error && addr == 0x5a)
		return -EREMOTEIO;
	if (size != I2C_SMBUS_BYTE_DATA)
		return -EOPNOTSUPP;
	if (command == fail_register)
		return -EREMOTEIO;
	if (rw == I2C_SMBUS_WRITE && command == READ_ONCE(control_block_register)) {
		reinit_completion(&control_release);
		WRITE_ONCE(control_blocked, true);
		if (!wait_for_completion_timeout(&control_release, msecs_to_jiffies(3000))) {
			WRITE_ONCE(control_blocked, false);
			return -ETIMEDOUT;
		}
		WRITE_ONCE(control_blocked, false);
	}
	if (rw == I2C_SMBUS_WRITE && command == write_fail_register && write_fail_budget) {
		if (write_fail_delivered)
			registers[command] = data->byte;
		if (write_fail_budget != UINT_MAX)
			write_fail_budget--;
		return -EREMOTEIO;
	}
	if (rw == I2C_SMBUS_WRITE &&
	    ((READ_ONCE(stream_fault) == 5 && command == FS3001_SYSCTRL) ||
	     (READ_ONCE(stream_fault) == 6 && command == FS3001_ACCKEY && data->byte) ||
	     (READ_ONCE(stream_fault) == 7 && command == FS3001_RAMACC && (data->byte & 3)) ||
	     (READ_ONCE(stream_fault) == 8 && captured && command == FS3001_RAMACC && !(data->byte & 3)) ||
	     (READ_ONCE(stream_fault) == 10 && command == FS3001_RAMACC && !(data->byte & 3))))
		return -EREMOTEIO;
	if (rw == I2C_SMBUS_WRITE && diag_restore_fault &&
	    command == FS3001_SWDIAG1 && !data->byte)
		return -EREMOTEIO;
	if (rw == I2C_SMBUS_READ) {
		if (rtp_model && command == FS3001_DIGSTAT) {
			if (rtp_fault == 11)
				return -EREMOTEIO;
			if (rtp_fault == 12)
				data->byte = 0;
			else if (rtp_fault == 13 && captured >= 16)
				data->byte = 0;
			else if ((registers[FS3001_SYSCTRL] & 3) >= 2 && f0_polls++ > 0)
				data->byte = 0;
			else
				data->byte = registers[command];
		} else if (rtp_model && command == FS3001_INTSTATR2) {
			data->byte = rtp_fault == 14 ? BIT(1) :
				rtp_fault != 15 && captured >= rtp_expected ? BIT(2) : 1;
		} else if (command == FS3001_RAMRDATA) {
			if (ram_pointer >= sizeof(ram_memory))
				return -EOVERFLOW;
			data->byte = ram_memory[ram_pointer++];
		} else if (command == FS3001_INTSTATR2 && READ_ONCE(stream_fault) == 3) {
			return -EREMOTEIO;
		} else if (command == FS3001_INTSTATR2 && READ_ONCE(stream_fault) == 4) {
			data->byte = 0;
		} else {
			data->byte = registers[command];
		}
	} else {
		registers[command] = data->byte;
		if (command == FS3001_SARCTRL && data->byte >= 0x90 && data->byte <= 0x93) {
			unsigned int sample = data->byte == 0x92 ? (diag_fault == 1 ? 99 : 200) :
				data->byte == 0x93 ? (diag_fault == 2 ? 351 : 220) :
				registers[FS3001_SWDIAG1] == 0xfa ? (diag_fault == 4 ? 513 : 500) :
				(diag_fault == 3 ? 505 : 512);

			registers[FS3001_SARTS_L] = sample & 255;
			registers[FS3001_SARTS_H] = sample >> 8;
		}
		if (command == FS3001_RAMADDR_H || command == FS3001_RAMADDR_L)
			ram_pointer = (registers[FS3001_RAMADDR_H] & 15) * 256 + registers[FS3001_RAMADDR_L];
		if (command == FS3001_OPCTRL) {
			registers[FS3001_STATUS] = data->byte & 1;
			if (rtp_model)
				registers[FS3001_DIGSTAT] = data->byte & 1 ? 0x20 : 0;
			if (data->byte == 1) {
				captured = mismatches = 0;
				starts++;
				f0_polls = 0;
			}
		}
	}
	return 0;
}

static int stream_transfer(struct i2c_adapter *adapter, struct i2c_msg *messages, int count)
{
	unsigned int i;

	if (count != 1 || messages[0].flags & I2C_M_RD || messages[0].len < 2)
		return -EOPNOTSUPP;
	if (messages[0].buf[0] == FS3001_RAMWDATA) {
		for (i = 1; i < messages[0].len; i++) {
			if (ram_pointer >= sizeof(ram_memory))
				return -EOVERFLOW;
			ram_memory[ram_pointer++] = messages[0].buf[i];
		}
		return 1;
	}
	if (messages[0].buf[0] != FS3001_RTPWDATA)
		return -EINVAL;
	if (READ_ONCE(stream_fault) == 1)
		return 0;
	if (READ_ONCE(stream_fault) == 2)
		return -EREMOTEIO;
	if (rtp_model && rtp_fault == 16 && captured >= 16)
		return -EREMOTEIO;
	if (READ_ONCE(stream_fault) == 9)
		usleep_range(100, 200);
	for (i = 1; i < messages[0].len; i++) {
		if (messages[0].buf[i] != ((captured * 29U + 7) & 255))
			mismatches++;
		captured++;
	}
	return 1;
}

static u32 ram_functionality(struct i2c_adapter *adapter)
{
	return I2C_FUNC_I2C | I2C_FUNC_SMBUS_BYTE_DATA;
}

static const struct i2c_algorithm ram_algorithm = {
	.master_xfer = stream_transfer, .smbus_xfer = ram_smbus, .functionality = ram_functionality,
};

static int ram_gpio_get(struct gpio_chip *chip, unsigned int pin)
{
	return !!(gpio_values & BIT(pin));
}

static void ram_gpio_set(struct gpio_chip *chip, unsigned int pin, int value)
{
	if (value)
		gpio_values |= BIT(pin);
	else
		gpio_values &= ~BIT(pin);
}

static int ram_gpio_input(struct gpio_chip *chip, unsigned int pin)
{
	gpio_directions |= BIT(pin);
	return 0;
}

static int ram_gpio_output(struct gpio_chip *chip, unsigned int pin, int value)
{
	gpio_directions &= ~BIT(pin);
	ram_gpio_set(chip, pin, value);
	return 0;
}

static int ram_gpio_direction(struct gpio_chip *chip, unsigned int pin)
{
	return !!(gpio_directions & BIT(pin));
}

static int ram_gpio_irq(struct gpio_chip *chip, unsigned int pin)
{
	return irq_error ? irq_error : pin == 1 ? ram_irq : -ENXIO;
}

static void ram_mask_irq(struct irq_data *data) { irq_masked = true; }
static void ram_unmask_irq(struct irq_data *data) { irq_masked = false; }
static int ram_irq_type(struct irq_data *data, unsigned int type)
{
	return type == IRQ_TYPE_EDGE_FALLING ? 0 : -EINVAL;
}
static struct irq_chip ram_irq_chip = {
	.name = "fs3001-ram-irq", .irq_mask = ram_mask_irq,
	.irq_unmask = ram_unmask_irq, .irq_set_type = ram_irq_type,
};
static int ram_map_irq(struct irq_domain *domain, unsigned int irq, irq_hw_number_t hw)
{
	irq_set_chip_and_handler(irq, &ram_irq_chip, handle_simple_irq);
	irq_set_noprobe(irq);
	return 0;
}
static const struct irq_domain_ops ram_irq_ops = { .map = ram_map_irq };

static void reset_registers(void)
{
	memset(registers, 0, sizeof(registers));
	registers[FS_REG_DEVID] = FS3001_CHIP_ID;
	registers[FS_REG_REVID] = FS3001_A2;
	registers[FS3001_CHIPINI] = BIT(1);
	registers[FS3001_SARTS_H] = 2;
	registers[FS3001_INTSTATR2] = 1;
	fail_register = -1;
	write_fail_register = control_block_register = -1;
	write_fail_budget = UINT_MAX;
	write_fail_delivered = false;
	primary_error = false;
	irq_error = transactions = 0;
	diag_fault = 0;
	diag_restore_fault = false;
}

static struct i2c_client *new_client(struct device_node *node)
{
	struct i2c_board_info info = { I2C_BOARD_INFO("fs3001-life-test", 0x5a) };

	info.of_node = node;
	return i2c_new_client_device(&ram_adapter, &info);
}

static void failed_probe(struct device_node *node, int expected)
{
	struct i2c_client *client = new_client(node);
	int ret;

	CHECK(!IS_ERR(client));
	if (IS_ERR(client))
		return;
	ret = foursemi_i2c_probe(client);
	CHECK(ret == expected);
	if (!ret)
		foursemi_i2c_remove(client);
	CHECK(!i2c_get_clientdata(client));
	i2c_unregister_device(client);
}

static void successful_probe(struct device_node *node, bool with_irq)
{
	struct i2c_client *client = new_client(node);
	struct foursemi *owner;
	struct fs3001 *fs;
	struct ff_effect effect = { .type = FF_RUMBLE };
	struct haptic_ctr command = { 0 };
	char buf[96];
	int ret;
	unsigned int pending;

	CHECK(!IS_ERR(client));
	if (IS_ERR(client))
		return;
	ret = foursemi_i2c_probe(client);
	CHECK(!ret);
	if (ret)
		goto out;
	owner = i2c_get_clientdata(client);
	fs = owner->fs3001;
	CHECK(fs->runtime_ready && fs->hardware_ready && fs->work_queue);
	CHECK(owner->i2c->addr == 0x5a);
	CHECK(owner->bus_i2c->addr == (primary_error ? 0x5b : 0x5a));
	CHECK(fs->dev == &client->dev);
	CHECK(fs->input_registered && fs->input_dev->ff);
	CHECK(fs->dts_info.fs3001_rtp_max == ARRAY_SIZE(fs->dts_info.fs3001_rtp_time) - 1);
	CHECK(fs->sysfs_registered && fs->led_registered);
	CHECK(fs->vib_dev.brightness_set_blocking && !fs->vib_dev.brightness_set);
	CHECK(fs->wakeup_enabled && device_may_wakeup(fs->dev));
	CHECK(fs->irq == (with_irq ? ram_irq : -1));
	CHECK(fs->ram_work_ready && delayed_work_pending(&fs->ram_work));
	/* All 65 sysfs callbacks now use their own I2C device, not this global. */
	CHECK(fs3001_f0_save_show(&client->dev, NULL, buf) > 0);
	CHECK(strstr(buf, "0x90") != NULL);
	CHECK(fs3001_haptics_upload_effect(fs->input_dev, &effect, NULL) == -EINVAL);
	effect.type = FF_PERIODIC;
	effect.u.periodic.waveform = FF_CUSTOM;
	effect.u.periodic.custom_len = 0;
	CHECK(fs3001_haptics_upload_effect(fs->input_dev, &effect, NULL) == -EINVAL);
	CHECK(fs3001_haptics_playback(fs->input_dev, 0, 1) == -EAGAIN);
	CHECK(fs3001_haptic_brightness_set(&fs->vib_dev, 1) == -EAGAIN);
	CHECK(fs3001_haptic_brightness_set(&fs->vib_dev, 0) == 0);
	pm_qos_enable(fs, true);
	pm_qos_enable(fs, true);
	CHECK(fs->qos_users == 2 && cpu_latency_qos_request_active(&fs->qos_request));
	pm_qos_enable(fs, false);
	CHECK(fs->qos_users == 1 && cpu_latency_qos_request_active(&fs->qos_request));
	if (with_irq) {
		CHECK(!generic_handle_irq_safe(ram_irq));
		synchronize_irq(ram_irq);
		CHECK(!atomic_read(&fs->is_in_rtp_loop));
	}
	fs3001_haptics_set_gain(fs->input_dev, 0x7fff);
	mutex_lock(&fs->haptic_audio.lock);
	CHECK(fs3001_haptic_audio_ctr_list_insert(&fs->haptic_audio, NULL, fs->dev) == -EINVAL);
	for (pending = 0; pending < FS3001_AUDIO_MAX_PENDING; pending++)
		CHECK(!fs3001_haptic_audio_ctr_list_insert(&fs->haptic_audio, &command, fs->dev));
	CHECK(fs3001_haptic_audio_ctr_list_insert(&fs->haptic_audio, &command, fs->dev) == -ENOSPC);
	fs3001_haptic_audio_ctr_list_clear(&fs->haptic_audio);
	mutex_unlock(&fs->haptic_audio.lock);
	CHECK(!fs3001_haptic_audio_ctr_list_insert(&fs->haptic_audio, &command, fs->dev));
	hrtimer_start(&fs->haptic_audio.timer, ms_to_ktime(100), HRTIMER_MODE_REL);
	hrtimer_start(&fs->timer, ms_to_ktime(100), HRTIMER_MODE_REL);
	if (with_irq) {
		/* Upload stores an effect independently; an active timer must not make
		 * it sleep for the current effect or inherit its stale RTP-stop flag.
		 */
		hrtimer_start(&fs->timer, ms_to_ktime(60000), HRTIMER_MODE_REL);
		effect = (struct ff_effect) { .type = FF_CONSTANT, .id = 0 };
		CHECK(!fs3001_haptics_upload_effect(fs->input_dev, &effect, NULL));
		CHECK(hrtimer_active(&fs->timer) && fs->ff_slots[0].valid);
		atomic_set(&fs->exit_in_rtp_loop, 1);
		CHECK(!fs3001_haptics_upload_effect(fs->input_dev, &effect, NULL));
	}
	foursemi_i2c_remove(client);
	CHECK(!i2c_get_clientdata(client));
	CHECK(fs->stopping && !fs->runtime_ready && !fs->work_queue);
	CHECK(!fs->input_dev && !fs->input_registered);
	CHECK(!fs->led_registered && !fs->sysfs_registered);
	CHECK(!fs->wakeup_enabled && !device_may_wakeup(fs->dev));
	CHECK(fs->irq == -1);
	CHECK(!cpu_latency_qos_request_active(&fs->qos_request));
	CHECK(!fs->qos_users && list_empty(&fs->haptic_audio.ctr_list));
	CHECK(!hrtimer_active(&fs->timer) && !hrtimer_active(&fs->haptic_audio.timer));
	CHECK(!work_pending(&fs->set_gain_work) && !work_pending(&fs->long_vibrate_work));
	CHECK(!delayed_work_pending(&fs->ram_work));
out:
	i2c_unregister_device(client);
}

static void calibration_probe(struct device_node *node, unsigned int trim, bool calibrates)
{
	struct i2c_client *client = new_client(node);
	struct fs3001 *fs;
	unsigned int previous_starts = starts;
	int result;

	CHECK(!IS_ERR(client));
	if (IS_ERR(client))
		return;
	result = foursemi_i2c_probe(client);
	CHECK(!result);
	if (!result) {
		fs = ((struct foursemi *)i2c_get_clientdata(client))->fs3001;
		CHECK(fs->f0_cali_data == trim);
		CHECK(starts == previous_starts + (calibrates ? 1 : 0));
		CHECK(fs->runtime_ready && fs->sysfs_registered);
		foursemi_i2c_remove(client);
	}
	CHECK(!i2c_get_clientdata(client));
	i2c_unregister_device(client);
}

static void run_boot_f0_tests(struct fs3001 *fs)
{
	static const struct {
		const char *name;
		int result;
		unsigned int trim;
	} tests[] = {
		{ "absent", -ENODATA, 0 }, { "decimal", 0, 144 },
		{ "hex", 0, 145 }, { "octal", 0, 146 }, { "zero", 0, 0 },
		{ "byte-max", 0, 255 }, { "duplicate", -EINVAL, 0 },
		{ "overflow", -ERANGE, 0 }, { "negative", -EINVAL, 0 },
		{ "malformed", -EINVAL, 0 }, { "nonul", -EINVAL, 0 },
		{ "embedded-nul", -EINVAL, 0 }, { "empty", -EINVAL, 0 },
		{ "long", -E2BIG, 0 }, { "quoted-other", -ENODATA, 0 },
	};
	struct device_node *root, *node;
	unsigned int i, trim, before;

	root = of_find_node_by_path("/fs3001-lifecycle-fixture/boot-f0");
	CHECK(root);
	if (!root)
		return;
	registers[FS3001_F0CALB_L] = registers[FS3001_F0TRK_L] = 2258 & 255;
	registers[FS3001_F0CALB_H] = registers[FS3001_F0TRK_H] = 2258 >> 8;
	registers[FS3001_FTUNEDS] = 0x92;
	fs->dts_info.fs3001_f0_cali_mode = FS3001_F0_CALI_MODE_AUTO;
	fs->dts_info.fs3001_f0_cali_data_mode = FS3001_F0_CALI_DATA_CMDLINE_MODE;
	CHECK(fs3001_read_boot_f0(NULL, &trim) == -ENODATA);
	for (i = 0; i < ARRAY_SIZE(tests); i++) {
		node = of_get_child_by_name(root, tests[i].name);
		CHECK(node);
		if (!node)
			continue;
		trim = 0xa7;
		CHECK(fs3001_read_boot_f0(node, &trim) == tests[i].result);
		CHECK(trim == (tests[i].result ? 0xa7 : tests[i].trim));
		fs->f0_cali_data = 0xa7;
		before = starts;
		CHECK(fs3001_haptic_init_f0(fs, node) ==
		      (tests[i].result == -ENODATA ? 0 : tests[i].result));
		CHECK(fs->f0_cali_data == (tests[i].result == -ENODATA ? 0x92 :
		      tests[i].result ? 0xa7 : tests[i].trim));
		CHECK(starts == before + (tests[i].result == -ENODATA ? 1 : 0));
		of_node_put(node);
	}
	fs->f0_cali_data = 0xa7;
	fail_register = FS3001_F0CALB_L;
	CHECK(fs3001_haptic_init_f0(fs, NULL) == -EREMOTEIO);
	CHECK(fs->f0_cali_data == 0xa7);
	fail_register = -1;
	fs->dts_info.fs3001_f0_cali_data_mode = FS3001_F0_CALI_DATA_SELF_MODE;
	before = transactions;
	CHECK(!fs3001_haptic_init_f0(fs, NULL) && fs->f0_cali_data == 0xa7);
	CHECK(transactions == before);
	fs->dts_info.fs3001_f0_cali_data_mode = FS3001_F0_CALI_DATA_DTS_MODE;
	fs->dts_info.fs3001_lk_f0_cali = 0;
	CHECK(!fs3001_haptic_init_f0(fs, NULL) && fs->f0_cali_data == 0xa7);
	CHECK(transactions == before);
	fs->dts_info.fs3001_lk_f0_cali = 256;
	CHECK(fs3001_haptic_init_f0(fs, NULL) == -ERANGE && fs->f0_cali_data == 0xa7);
	fs->dts_info.fs3001_f0_cali_data_mode = 3;
	CHECK(fs3001_haptic_init_f0(fs, NULL) == -EINVAL && fs->f0_cali_data == 0xa7);
	CHECK(transactions == before);
	fs->dts_info.fs3001_f0_cali_data_mode = FS3001_F0_CALI_DATA_DTS_MODE;
	fs->dts_info.fs3001_lk_f0_cali = 0x90;
	CHECK(!fs3001_haptic_init_f0(fs, NULL) && fs->f0_cali_data == 0x90);
	CHECK(transactions == before);
	of_node_put(root);
}

static ssize_t control_request(struct fs3001 *fs, struct fs3001_device_attribute *entry,
			       const char *request)
{
	return fs3001_sysfs_store(fs->dev, &entry->attribute, request, strlen(request));
}

static void run_control_tests(struct fs3001 *fs)
{
	static const struct {
		struct fs3001_device_attribute *entry;
		const char *request;
		int error;
	} bad[] = {
		{ &fs_attr_seq, "0 100", -ERANGE }, { &fs_attr_seq, "8 1", -EINVAL },
		{ &fs_attr_loop, "0 10", -ERANGE }, { &fs_attr_loop, "8 1", -EINVAL },
		{ &fs_attr_index, "128", -ERANGE }, { &fs_attr_register, "100 1", -ERANGE },
		{ &fs_attr_register, "e8 1", -ERANGE }, { &fs_attr_register, "10 2", -EOPNOTSUPP },
		{ &fs_attr_register, "12 1", -EOPNOTSUPP }, { &fs_attr_register, "e0 1", -EOPNOTSUPP },
		{ &fs_attr_registers, "5f01 ffff ffff ffff ffff ffff ffff ffff ffff 1201", -EOPNOTSUPP },
		{ &fs_attr_cont_drv_lvl, "20 100", -ERANGE },
		{ &fs_attr_cont_drv_time, "20 100", -ERANGE }, { &fs_attr_brk_times, "100", -ERANGE },
		{ &fs_attr_debug_enable, "100000000", -ERANGE }, { &fs_attr_auto_brake, "2", -ERANGE },
		{ &fs_attr_bypass_system_gain, "-1", -EINVAL }, { &fs_attr_effect_id, "80", -ERANGE },
		{ &fs_attr_buf_size, "0", -ERANGE }, { &fs_attr_Qos_time, "2147483648", -ERANGE },
		{ &fs_attr_state, "1", -EOPNOTSUPP }, { &fs_attr_reset, "2", -EINVAL },
	};
	static const struct {
		struct fs3001_device_attribute *entry;
		u8 address;
	} reads[] = {
		{ &fs_attr_gain, FS3001_GAINCFG }, { &fs_attr_index, FS3001_WFSCFG1 },
		{ &fs_attr_seq, FS3001_WFSCFG2 }, { &fs_attr_loop, FS3001_WFSLOOP2 },
		{ &fs_attr_cont, FS3001_F0TRK_H }, { &fs_attr_register, FS3001_DRVCFG1 },
	};
	char *page = kmalloc(PAGE_SIZE, GFP_KERNEL);
	u8 saved_seq[FS3001_SEQUENCER_SIZE];
	unsigned int i, before, old_first, old_second;
	int saved_cache;

	CHECK(page);
	if (!page)
		return;
	for (i = 0; i < ARRAY_SIZE(bad); i++) {
		before = transactions;
		CHECK(control_request(fs, bad[i].entry, bad[i].request) == bad[i].error);
		CHECK(transactions == before && !fs->control_active);
	}
	registers[FS3001_WFSCFG1] = 0x80;
	CHECK(control_request(fs, &fs_attr_seq, "0 3") == 3);
	CHECK(registers[FS3001_WFSCFG1] == 0x83 && fs->seq[0] == 3);
	registers[FS3001_WFSCFG1] = 2;
	fs->seq[0] = 127;
	CHECK(fs3001_sysfs_show(fs->dev, &fs_attr_seq.attribute, page) > 0);
	CHECK(fs->seq[0] == 2);
	memcpy(saved_seq, fs->seq, sizeof(saved_seq));
	for (i = 0; i < ARRAY_SIZE(reads); i++) {
		fail_register = reads[i].address;
		CHECK(fs3001_sysfs_show(fs->dev, &reads[i].entry->attribute, page) == -EREMOTEIO);
		CHECK(!fs->control_active && !registers[FS3001_ACCKEY]);
	}
	CHECK(!memcmp(saved_seq, fs->seq, sizeof(saved_seq)));
	fail_register = -1;
	registers[FS3001_WFSLOOP1] = 0xa0;
	CHECK(control_request(fs, &fs_attr_loop, "0 e") == 3);
	CHECK(registers[FS3001_WFSLOOP1] == 0xae && fs->loop[0] == 14);
	CHECK(control_request(fs, &fs_attr_loop, "1 3") == 3);
	CHECK(registers[FS3001_WFSLOOP1] == 0x3e && fs->loop[1] == 3);
	CHECK(control_request(fs, &fs_attr_index, "127") == 3);
	CHECK((registers[FS3001_WFSCFG1] & 127) == 127 && fs->seq[0] == 127 && fs->loop[0] == 15);
	CHECK(control_request(fs, &fs_attr_cont_drv_lvl, "61 62") == 5);
	old_first = fs->dts_info.fs3001_cont_drv1_lvl;
	old_second = fs->dts_info.fs3001_cont_drv2_lvl;
	write_fail_register = FS3001_DRVCFG2;
	write_fail_budget = FS3001_I2C_RETRIES;
	write_fail_delivered = true;
	CHECK(control_request(fs, &fs_attr_cont_drv_lvl, "21 22") == -EREMOTEIO);
	CHECK(!write_fail_budget && registers[FS3001_DRVCFG1] == old_first &&
	      registers[FS3001_DRVCFG2] == old_second);
	CHECK(fs->dts_info.fs3001_cont_drv1_lvl == old_first &&
	      fs->dts_info.fs3001_cont_drv2_lvl == old_second);
	write_fail_register = FS3001_DRVCFG4;
	write_fail_budget = UINT_MAX;
	CHECK(control_request(fs, &fs_attr_cont_drv_time, "21 22") == -EREMOTEIO);
	CHECK(!fs->ram_init);
	write_fail_register = -1;
	write_fail_delivered = false;
	CHECK(!load_test_ram());
	saved_cache = fs->gain;
	write_fail_register = FS3001_GAINCFG;
	CHECK(control_request(fs, &fs_attr_gain, "96") == -EREMOTEIO);
	CHECK(fs->gain == saved_cache && !fs->ram_init);
	write_fail_register = -1;
	CHECK(!load_test_ram());
	CHECK(control_request(fs, &fs_attr_gain, "96") == 2 && fs->gain == 96);
	CHECK(!fs3001_control_claim(fs, &fs_attr_seq) && fs->control_active);
	fs->ff_slots[0].valid = true;
	CHECK(fs3001_haptics_playback(fs->input_dev, 0, 1) == -EBUSY);
	fs->new_gain = 0x1234;
	fs3001_haptics_set_gain(fs->input_dev, 0x7fff);
	CHECK(fs->new_gain == 0x1234 && !work_pending(&fs->set_gain_work));
	CHECK(fs3001_haptic_brightness_apply(&fs->vib_dev, 1) == -EBUSY);
	fs3001_control_release(fs, &fs_attr_seq);
	CHECK(!fs->control_active);
	fs->state = 1;
	before = transactions;
	CHECK(control_request(fs, &fs_attr_reset, "1") == -EBUSY);
	CHECK(control_request(fs, &fs_attr_seq, "0 1") == -EBUSY);
	CHECK(transactions == before);
	fs3001_ram_work_routine(&fs->ram_work.work);
	CHECK(transactions == before && fs->ram_init && delayed_work_pending(&fs->ram_work));
	cancel_delayed_work_sync(&fs->ram_work);
	fs->state = 0;
	fail_register = FS3001_BWAVCTRL;
	CHECK(control_request(fs, &fs_attr_reset, "1") == -EREMOTEIO);
	CHECK(!fs->hardware_ready && !fs->ram_init && !fs->ram.len && !fs->initializing);
	CHECK(fs3001_haptics_playback(fs->input_dev, 0, 1) == -EAGAIN);
	CHECK(fs3001_sysfs_show(fs->dev, &fs_attr_gain.attribute, page) == -EAGAIN);
	fail_register = -1;
	CHECK(control_request(fs, &fs_attr_reset, "1") == 1);
	CHECK(fs->hardware_ready && !fs->ram_init && !fs->ram.len && !fs->control_active);
	CHECK(!irq_masked && !fs->initializing && !fs->state && fs->ff_active_id == -1);
	memset(&fs->ff_slots[0], 0, sizeof(fs->ff_slots[0]));
	CHECK(!load_test_ram());
	kfree(page);
}

struct rtp_waiter {
	struct fs3001 *fs;
	const u8 *data;
	int result;
	struct completion done;
};

static int rtp_cancel_waiter(void *context)
{
	struct rtp_waiter *waiter = context;

	mutex_lock(&waiter->fs->lock);
	waiter->result = fs3001_rtp_transfer(waiter->fs, waiter->data, 32,
					   READ_ONCE(waiter->fs->playback_generation));
	mutex_unlock(&waiter->fs->lock);
	complete(&waiter->done);
	return 0;
}

static void run_rtp_tests(void)
{
	static const u8 fail_regs[] = {
		FS3001_SYSCTRL, FS3001_FDETCTRL, FS3001_INTMASK2, FS3001_INTSTAT1,
		FS3001_INTSTAT2, FS3001_VCOMPCTRL, FS3001_GAINCFG, FS3001_ACCKEY,
		FS3001_ANACTRL, FS3001_OPCTRL, FS3001_RAMACC,
	};
	struct fs3001 *fs = ((struct foursemi *)i2c_get_clientdata(live_client))->fs3001;
	struct task_struct *thread;
	struct rtp_waiter waiter = { .fs = fs };
	u8 bytes[1024];
	char *page;
	unsigned int i, length, saved_len;
	int result;

	for (i = 0; i < sizeof(bytes); i++)
		bytes[i] = (i * 29U + 7) & 255;
	rtp_model = true;
	mutex_lock(&fs->lock);
	run_boot_f0_tests(fs);
	mutex_unlock(&fs->lock);
	run_control_tests(fs);
	for (length = 1; length <= 300; length++) {
		rtp_expected = length;
		mutex_lock(&fs->lock);
		result = fs3001_rtp_transfer(fs, bytes, length, fs->playback_generation);
		mutex_unlock(&fs->lock);
		CHECK(!result);
		CHECK(captured == length && !mismatches && fs->rtp_cnt == length);
		CHECK(!fs->rtp_init && !fs->rtp_routine_on && !fs->qos_users);
		CHECK(!cpu_latency_qos_request_active(&fs->qos_request));
		CHECK(!(registers[FS3001_RAMACC] & 3) && !registers[FS3001_OPCTRL]);
	}
	for (i = 0; i < ARRAY_SIZE(fail_regs); i++) {
		fail_register = fail_regs[i];
		rtp_expected = 32;
		mutex_lock(&fs->lock);
		result = fs3001_rtp_transfer(fs, bytes, 32, fs->playback_generation);
		mutex_unlock(&fs->lock);
		CHECK(result == -EREMOTEIO && !fs->rtp_cnt);
		CHECK(!fs->rtp_init && !fs->rtp_routine_on && !fs->qos_users);
		fail_register = -1;
		CHECK(!load_test_ram());
	}
	for (i = 1; i <= 2; i++) {
		stream_fault = i;
		mutex_lock(&fs->lock);
		result = fs3001_rtp_transfer(fs, bytes, 32, fs->playback_generation);
		mutex_unlock(&fs->lock);
		CHECK(result == (i == 1 ? -EIO : -EREMOTEIO));
		CHECK(!fs->rtp_cnt && !captured);
		stream_fault = 0;
	}
	for (rtp_fault = 11; rtp_fault <= 16; rtp_fault++) {
		mutex_lock(&fs->lock);
		result = fs3001_rtp_transfer(fs, bytes, 32, fs->playback_generation);
		mutex_unlock(&fs->lock);
		CHECK(result == (rtp_fault == 11 || rtp_fault == 16 ? -EREMOTEIO :
			rtp_fault == 13 ? -EIO : -ETIMEDOUT));
		CHECK(!fs->rtp_routine_on && !fs->qos_users && !fs->microsecond);
		CHECK(fs->rtp_cnt == (rtp_fault == 13 || rtp_fault == 16 ? 16 :
			rtp_fault == 15 ? 32 : 0));
	}
	rtp_fault = 0;
	/* FIFO wait must observe generation cancellation while no IRQ is needed. */
	rtp_fault = 14;
	init_completion(&waiter.done);
	waiter.data = bytes;
	thread = kthread_run(rtp_cancel_waiter, &waiter, "fs3001-rtp-cancel");
	CHECK(!IS_ERR(thread));
	if (!IS_ERR(thread)) {
		get_task_struct(thread);
		for (i = 0; i < 100 && !waitqueue_active(&fs->wait_q); i++)
			msleep(1);
		CHECK(waitqueue_active(&fs->wait_q));
		WRITE_ONCE(fs->playback_generation, fs->playback_generation + 1);
		wake_up_all(&fs->wait_q);
		CHECK(wait_for_completion_timeout(&waiter.done, msecs_to_jiffies(1000)));
		kthread_stop(thread);
		put_task_struct(thread);
		CHECK(waiter.result == -ECANCELED && !fs->rtp_cnt);
	}
	rtp_fault = 0;
	mutex_lock(&fs->lock);
	CHECK(fs3001_rtp_transfer(fs, NULL, 32, fs->playback_generation) == -EINVAL);
	CHECK(fs3001_rtp_transfer(fs, bytes, 0, fs->playback_generation) == -EINVAL);
	CHECK(fs3001_rtp_transfer(fs, bytes, SIZE_MAX, fs->playback_generation) == -EINVAL);
	CHECK(fs3001_rtp_transfer(fs, bytes, 32, fs->playback_generation - 1) == -ECANCELED);
	/* F0 measurements use real programming/readback and must retain failures. */
	registers[FS3001_F0CALB_L] = registers[FS3001_F0TRK_L] = 2258 & 255;
	registers[FS3001_F0CALB_H] = registers[FS3001_F0TRK_H] = 2258 >> 8;
	registers[FS3001_FTUNEDS] = 0x92;
	fs->dts_info.fs3001_f0_cali_mode = FS3001_F0_CALI_MODE_AUTO;
	CHECK(!fs3001_haptic_f0_calibration(fs));
	CHECK(fs->f0_cali_data == 0x92 && registers[FS3001_FTUNECFG] == 0x92);
	fs->dts_info.fs3001_f0_cali_mode = FS3001_F0_CALI_MODE_FORMULA;
	CHECK(!fs3001_haptic_f0_calibration(fs));
	CHECK(fs->f0_cali_data == 0x90 && registers[FS3001_FTUNECFG] == 0x90);
	fail_register = FS3001_F0CALB_L;
	CHECK(fs3001_haptic_f0_calibration(fs) == -EREMOTEIO);
	CHECK(fs->f0_cali_data == 0x90 && registers[FS3001_FTUNECFG] == 0x90);
	fail_register = -1;
	registers[FS3001_F0CALB_L] = registers[FS3001_F0CALB_H] = 0;
	CHECK(fs3001_haptic_f0_calibration(fs) == -ERANGE);
	CHECK(fs->f0_cali_data == 0x90 && registers[FS3001_FTUNECFG] == 0x90);
	mutex_unlock(&fs->lock);
	/* Diagnostic programming, invalid measurements and cleanup run through the
	 * real helpers. Only SAR values and fault responses come from this RAM bus.
	 */
	mutex_lock(&fs->lock);
	CHECK(fs->offset == 512);
	CHECK(!fs3001_haptic_get_lra_resistance(fs) && fs->lra == 600);
	for (i = 1; i <= 4; i++) {
		unsigned int saved = fs->offset, resistance = fs->lra;

		diag_fault = i;
		result = i < 4 ? fs3001_haptic_offset_calibration(fs) : fs3001_haptic_get_lra_resistance(fs);
		CHECK(result == -ERANGE);
		CHECK(fs->offset == saved && fs->lra == resistance);
		CHECK(!registers[FS3001_SWDIAG1] && !registers[FS3001_SARCTRL] &&
		      !registers[FS3001_ACCKEY]);
	}
	diag_fault = 0;
	{
		static const u8 diag_registers[] = {
			FS3001_INTCTRL, FS3001_ANACTRL, FS3001_SWDIAG1, FS3001_SARCTRL,
			FS3001_ACCKEY, FS3001_SARTS_L, FS3001_SARTS_H, FS3001_DIAGLRA_L,
			FS3001_DIAGLRA_H,
		};

		for (i = 0; i < ARRAY_SIZE(diag_registers); i++) {
			fail_register = diag_registers[i];
			CHECK(fs3001_haptic_offset_calibration(fs) == -EREMOTEIO);
			CHECK(fs->offset == 512);
			fail_register = -1;
			registers[FS3001_SWDIAG1] = registers[FS3001_SARCTRL] = 0;
			CHECK(!fs3001_haptic_offset_calibration(fs));
		}
	}
	registers[FS3001_INTCTRL] = 0x25;
	registers[FS3001_ANACTRL] = 0x10;
	CHECK(!fs3001_haptic_offset_calibration(fs));
	CHECK(registers[FS3001_INTCTRL] == 0x25 && registers[FS3001_ANACTRL] == 0x10);
	registers[FS3001_INTCTRL] = registers[FS3001_ANACTRL] = 0;
	diag_restore_fault = true;
	CHECK(fs3001_haptic_get_lra_resistance(fs) == -EREMOTEIO && !fs->ram_init);
	diag_restore_fault = false;
	registers[FS3001_SWDIAG1] = 0;
	mutex_unlock(&fs->lock);
	/* A sysfs show has one page, even when the validated RAM image is larger. */
	rtp_model = false;
	page = kmalloc(PAGE_SIZE + 32, GFP_KERNEL);
	CHECK(page);
	if (page) {
		u8 gain = registers[FS3001_PGACTRL];

		fs->dts_info.fs3001_lr_pgagain = 3;
		CHECK(fs3001_lra_resistance_show(fs->dev, NULL, page) > 0);
		CHECK(registers[FS3001_PGACTRL] == gain && fs->offset == 512);
		fs->dts_info.fs3001_lr_pgagain = fs->dts_info.fs3001_brk_pgagain;
		fail_register = FS3001_PGACTRL;
		CHECK(fs3001_lra_resistance_show(fs->dev, NULL, page) == -EREMOTEIO);
		fail_register = FS3001_BATS_H;
		fs->vbat = 4321;
		CHECK(fs3001_vbat_monitor_show(fs->dev, NULL, page) == -EREMOTEIO);
		CHECK(fs->vbat == 4321);
		fail_register = -1;
		registers[FS3001_BATS_L] = 700 & 255;
		registers[FS3001_BATS_H] = 700 >> 8;
		CHECK(fs3001_vbat_monitor_show(fs->dev, NULL, page) > 0 && fs->vbat == 4101);
		saved_len = fs->ram.len;
		fs->ram.len = 0;
		CHECK(fs3001_ram_update_show(fs->dev, NULL, page) == -EAGAIN);
		fs->ram.len = saved_len;
		CHECK(!load_test_ram_size(3072));
		memset(page, 0xa7, PAGE_SIZE + 32);
		result = fs3001_ram_update_show(fs->dev, NULL, page);
		CHECK(result > 0 && result < PAGE_SIZE && strstr(page, "[truncated]"));
		for (i = PAGE_SIZE; i < PAGE_SIZE + 32; i++)
			CHECK((u8)page[i] == 0xa7);
		CHECK(!(registers[FS3001_RAMACC] & 3));
		kfree(page);
	}
	CHECK(!load_test_ram());
	pr_info("FS3001-RTP cases=%u failures=%u\n", cases, failures);
}

static int __init fs3001_lifecycle_init(void)
{
	struct device_node *marker, *supplier = NULL, *active = NULL, *noirq = NULL;
	struct device_node *alternate = NULL, *bad_rtp = NULL, *bad_registers = NULL;
	struct device_node *self_mode = NULL, *zero_mode = NULL, *cmdline_mode = NULL;
	struct device_node *bad_mode = NULL, *bad_trim = NULL;
	struct platform_device *parent = NULL;
	struct i2c_client *busy;
	const char *model;
	unsigned int pass;
	int ret;
	bool gpio_registered = false;

	(void)foursemi_i2c_init;
	(void)foursemi_i2c_exit;
	marker = of_find_node_by_path("/fs3001-lifecycle-fixture");
	if (!marker)
		return -ENODEV;
	of_node_put(marker);
	if (of_property_read_string(of_root, "model", &model) || strcmp(model, "linux,dummy-virt"))
		return -ENODEV;
	supplier = of_find_node_by_path("/fs3001-lifecycle-fixture/gpio");
	active = of_find_node_by_path("/fs3001-lifecycle-fixture/active");
	noirq = of_find_node_by_path("/fs3001-lifecycle-fixture/noirq");
	alternate = of_find_node_by_path("/fs3001-lifecycle-fixture/alternate");
	bad_rtp = of_find_node_by_path("/fs3001-lifecycle-fixture/bad-rtp");
	bad_registers = of_find_node_by_path("/fs3001-lifecycle-fixture/bad-registers");
	self_mode = of_find_node_by_path("/fs3001-lifecycle-fixture/boot-self");
	zero_mode = of_find_node_by_path("/fs3001-lifecycle-fixture/boot-dts-zero");
	cmdline_mode = of_find_node_by_path("/fs3001-lifecycle-fixture/boot-cmdline");
	bad_mode = of_find_node_by_path("/fs3001-lifecycle-fixture/boot-bad-mode");
	bad_trim = of_find_node_by_path("/fs3001-lifecycle-fixture/boot-bad-trim");
	if (!supplier || !active || !noirq || !alternate || !bad_rtp || !bad_registers ||
	    !self_mode || !zero_mode || !cmdline_mode || !bad_mode || !bad_trim) {
		ret = -EINVAL;
		goto out_nodes;
	}
	strscpy(ram_adapter.name, "fs3001-lifecycle-ram", sizeof(ram_adapter.name));
	ram_adapter.owner = THIS_MODULE;
	ram_adapter.algo = &ram_algorithm;
	ret = i2c_add_adapter(&ram_adapter);
	if (ret)
		goto out_nodes;
	reset_registers();
	failed_probe(NULL, -EINVAL);
	failed_probe(active, -EPROBE_DEFER);
	ram_domain = irq_domain_create_linear(NULL, 1, &ram_irq_ops, NULL);
	if (!ram_domain) {
		ret = -ENOMEM;
		goto out_adapter;
	}
	ram_irq = irq_create_mapping(ram_domain, 0);
	if (!ram_irq) {
		ret = -ENOMEM;
		goto out_domain;
	}
	parent = platform_device_alloc("fs3001-ram-gpio", PLATFORM_DEVID_NONE);
	if (!parent) {
		ret = -ENOMEM;
		goto out_irq;
	}
	parent->dev.of_node = of_node_get(supplier);
	ret = platform_device_add(parent);
	if (ret)
		goto out_parent;
	ram_gpio = (struct gpio_chip) {
		.label = "fs3001-ram-gpio", .owner = THIS_MODULE, .parent = &parent->dev,
		.base = -1, .ngpio = 2, .can_sleep = true,
		.get = ram_gpio_get, .set = ram_gpio_set, .get_direction = ram_gpio_direction,
		.direction_input = ram_gpio_input, .direction_output = ram_gpio_output,
		.to_irq = ram_gpio_irq,
	};
	ret = gpiochip_add_data(&ram_gpio, NULL);
	if (ret)
		goto out_parent;
	gpio_registered = true;
	for (pass = 0; pass < 3; pass++) {
		reset_registers();
		fail_register = FS_REG_RESET;
		failed_probe(active, -EREMOTEIO);
		reset_registers();
		fail_register = FS3001_CHIPINI;
		failed_probe(active, -EREMOTEIO);
		reset_registers();
		registers[FS3001_CHIPINI] = 0;
		failed_probe(active, -ENODEV);
		reset_registers();
		fail_register = FS3001_BWAVCTRL;
		failed_probe(active, -EREMOTEIO);
		reset_registers();
		failed_probe(bad_rtp, -EINVAL);
		reset_registers();
		failed_probe(bad_registers, -EINVAL);
		for (diag_fault = 1; diag_fault <= 3; diag_fault++)
			failed_probe(active, -ERANGE);
		reset_registers();
		irq_error = -ENXIO;
		failed_probe(active, -ENXIO);
		reset_registers();
		successful_probe(active, true);
		reset_registers();
		successful_probe(noirq, false);
		reset_registers();
		busy = i2c_new_dummy_device(&ram_adapter, 0x5b);
		CHECK(!IS_ERR(busy));
		if (!IS_ERR(busy)) {
			primary_error = true;
			failed_probe(alternate, -EBUSY);
			i2c_unregister_device(busy);
		}
		reset_registers();
		primary_error = true;
		successful_probe(alternate, false);
		busy = i2c_new_dummy_device(&ram_adapter, 0x5b);
		CHECK(!IS_ERR(busy));
		if (!IS_ERR(busy))
			i2c_unregister_device(busy);
	}
	reset_registers();
	/* Stock probe at 0xd10..0xd18 seeds both trims with 0x90 before init.
	 * Modes 0 and empty-DT mode 2 retain that value without measuring F0.
	 */
	calibration_probe(self_mode, 0x90, false);
	reset_registers();
	calibration_probe(zero_mode, 0x90, false);
	reset_registers();
	failed_probe(bad_mode, -EINVAL);
	reset_registers();
	failed_probe(bad_trim, -ERANGE);
	reset_registers();
	rtp_model = true;
	registers[FS3001_F0CALB_L] = registers[FS3001_F0TRK_L] = 2258 & 255;
	registers[FS3001_F0CALB_H] = registers[FS3001_F0TRK_H] = 2258 >> 8;
	registers[FS3001_FTUNEDS] = 0x92;
	calibration_probe(cmdline_mode, 0x92, true);
	rtp_model = false;
	ret = failures ? -EINVAL : 0;
	if (!ret && transport) {
		reset_registers();
		live_client = new_client(active);
		if (IS_ERR(live_client)) {
			ret = PTR_ERR(live_client);
			live_client = NULL;
		} else {
			ret = foursemi_i2c_probe(live_client);
			if (!ret) {
				struct fs3001 *fs = ((struct foursemi *)i2c_get_clientdata(live_client))->fs3001;

				cancel_delayed_work_sync(&fs->ram_work);
				ram_adapter.quirks = &stream_quirks;
				ret = load_test_ram();
				if (!ret && ff_tests) {
					rtp_model = true;
					rtp_expected = 64;
				}
				if (!ret && rtp_tests) {
					run_rtp_tests();
					ret = failures ? -EINVAL : 0;
				}
			}
			if (ret) {
				foursemi_i2c_remove(live_client);
				i2c_unregister_device(live_client);
				live_client = NULL;
			}
		}
		if (!ret) {
			live_parent = parent;
			goto out_nodes;
		}
	}
	pr_info("FS3001-LIFE cases=%u failures=%u\n", cases, failures);
	if (gpio_registered)
		gpiochip_remove(&ram_gpio);
out_parent:
	if (device_is_registered(&parent->dev))
		platform_device_del(parent);
	of_node_put(parent->dev.of_node);
	parent->dev.of_node = NULL;
	platform_device_put(parent);
out_irq:
	irq_dispose_mapping(ram_irq);
out_domain:
	irq_domain_remove(ram_domain);
out_adapter:
	i2c_del_adapter(&ram_adapter);
out_nodes:
	of_node_put(bad_trim);
	of_node_put(bad_mode);
	of_node_put(cmdline_mode);
	of_node_put(zero_mode);
	of_node_put(self_mode);
	of_node_put(bad_registers);
	of_node_put(bad_rtp);
	of_node_put(alternate);
	of_node_put(noirq);
	of_node_put(active);
	of_node_put(supplier);
	return ret;
}

static void __exit fs3001_lifecycle_exit(void)
{
	if (!live_parent)
		return;
	if (live_client) {
		foursemi_i2c_remove(live_client);
		i2c_unregister_device(live_client);
		live_client = NULL;
	}
	gpiochip_remove(&ram_gpio);
	platform_device_del(live_parent);
	of_node_put(live_parent->dev.of_node);
	live_parent->dev.of_node = NULL;
	platform_device_put(live_parent);
	live_parent = NULL;
	irq_dispose_mapping(ram_irq);
	irq_domain_remove(ram_domain);
	i2c_del_adapter(&ram_adapter);
}
module_init(fs3001_lifecycle_init);
module_exit(fs3001_lifecycle_exit);
