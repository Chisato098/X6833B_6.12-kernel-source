#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/i2c.h>
#include <linux/gpio.h>
#include <linux/of_gpio.h>
#include <linux/pinctrl/consumer.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/firmware.h>
#include <linux/slab.h>
#include <linux/version.h>
#include <linux/interrupt.h>
#include <linux/debugfs.h>
#include <linux/miscdevice.h>
#include <linux/uaccess.h>
#include <linux/syscalls.h>
#include <linux/power_supply.h>
#include <linux/pm_qos.h>
#include <linux/pm_wakeup.h>
#include <linux/pm_wakeirq.h>
#include <linux/jiffies.h>
#include <linux/vmalloc.h>
#include <linux/proc_fs.h>
#include "fshaptic.h"
#include "fshaptic3001.h"

static char *FSERROR = "FSERROR";
static char *FSREAD = "FSREAD";
static char *FSWRITE = "FSWRITE";

#define FOURSEMI_I2C_NAME ("fshaptic")
#define FOURSEMI_HAPTIC_NAME ("fshaptic")
#define FS_READ_CHIPID_RETRIES (5)
#define FS_I2C_RETRIES (2)
#define FS3001_CHIP_ID (0x25)
#define FS_REG_DEVID (0x01)
#define FS_REG_REVID (0x02)
#define FS_REG_RESET (0x10)

#ifdef ENABLE_PIN_CONTROL
const char *const pctl_names[] = {
	"foursemi_reset_reset",
	"foursemi_reset_active",
	"foursemi_interrupt_active",
};
#endif

static int foursemi_i2c_read(struct foursemi *foursemi, unsigned char reg_addr,
			     unsigned char *reg_data)
{
	int ret = -1;
	unsigned char cnt = 0;

	while (cnt < FS_I2C_RETRIES) {
		ret = i2c_smbus_read_byte_data(foursemi->bus_i2c, reg_addr);
		if (ret < 0) {
			pr_err("%s:i2c_read addr=0x%02X, cnt=%d error=%d\n",
			       FSERROR, reg_addr, cnt, ret);
		} else {
			*reg_data = ret;
			pr_info("%s,addr=0x%02X, data=0x%02X\n", FSREAD,
				reg_addr, ret);
			break;
		}
		cnt++;
		usleep_range(2000, 3000);
	}

	return ret;
}

static int foursemi_i2c_write(struct foursemi *foursemi, unsigned char reg_addr,
			      unsigned char reg_data)
{
	int ret = -1;
	unsigned char cnt = 0;

	while (cnt < FS_I2C_RETRIES) {
		ret = i2c_smbus_write_byte_data(foursemi->bus_i2c, reg_addr,
						reg_data);
		if (ret < 0) {
			pr_err("%s:i2c_write addr=0x%02X, data=0x%02X, cnt=%d, error=%d\n",
			       FSERROR, reg_addr, reg_data, cnt, ret);
		} else {
			pr_info("%s,addr=0x%02X, data=0x%02X\n", FSWRITE,
				reg_addr, reg_data);
			break;
		}
		cnt++;
		usleep_range(2000, 3000);
	}

	return ret;
}

#ifdef ENABLE_PIN_CONTROL
static int select_pin_ctl(struct foursemi *foursemi, const char *name)
{
	size_t i;
	int rc;

	for (i = 0; i < ARRAY_SIZE(foursemi->pinctrl_state); i++) {
		const char *n = pctl_names[i];

		if (!strncmp(n, name, strlen(n))) {
			rc = pinctrl_select_state(foursemi->foursemi_pinctrl,
						  foursemi->pinctrl_state[i]);
			if (rc)
				pr_err("%s:cannot select '%s'\n", FSERROR,
				       name);
			else
				pr_info("selected '%s'\n", name);
			goto exit;
		}
	}

	rc = -EINVAL;
	pr_info("%s: not found\n", name);

exit:
	return rc;
}

//use select_pin_ctl to set pin as foursemi_interrupt_active setting
static int foursemi_set_interrupt(struct foursemi *foursemi)
{
	int rc = select_pin_ctl(foursemi, "foursemi_interrupt_active");
	return rc;
}
#endif

static int foursemi_hw_reset(struct foursemi *foursemi)
{
#ifdef ENABLE_PIN_CONTROL
	int rc = 0;
#endif
	pr_info("enter\n");

	if (foursemi == NULL) {
		pr_err("%s:foursemi is NULL\n", FSERROR);
		return -EINVAL;
	}

#ifdef ENABLE_PIN_CONTROL
	if (foursemi->enable_pin_control) {
		rc = select_pin_ctl(foursemi, "foursemi_reset_active");
		if (rc)
			return rc;
		msleep(5);
		rc = select_pin_ctl(foursemi, "foursemi_reset_reset");
		if (rc)
			return rc;
		msleep(5);
		return select_pin_ctl(foursemi, "foursemi_reset_active");
	}
#endif
	if (foursemi && gpio_is_valid(foursemi->reset_gpio)) {
		gpio_set_value_cansleep(foursemi->reset_gpio, 0);
		usleep_range(1000, 2000);
		gpio_set_value_cansleep(foursemi->reset_gpio, 1);
		usleep_range(3500, 4000);
		pr_info("hw_reset success\n");
	} else {
		pr_err("%s:hw_reset fail\n", FSERROR);
		return -EINVAL;
	}

	return 0;
}

int foursemi_haptic_softreset(struct foursemi *foursemi)
{
	int ret;

	ret = foursemi_i2c_write(foursemi, FS_REG_RESET, 0x02);
	if (ret < 0)
		return ret;
	usleep_range(2000, 2500);
	return 0;
}

static int foursemi_read_chipid(struct foursemi *foursemi, unsigned char *reg,
				unsigned char type)
{
	int ret = -1;
	unsigned char cnt = 0;

	pr_info("foursemi i2c addr = 0x%02x", foursemi->i2c->addr);
	while (cnt < FS_I2C_RETRIES) {
		ret = i2c_smbus_read_byte_data(foursemi->bus_i2c, FS_REG_DEVID);
		if (ret < 0) {
			if (type == FS_FIRST_TRY) {
				pr_info("reading chip id\n");
			} else if (type == FS_LAST_TRY) {
				pr_err("%s:i2c_read cnt=%d error=%d\n", FSERROR,
				       cnt, ret);
			} else {
				pr_err("%s:type is error\n", FSERROR);
			}
		} else {
			*reg = ret;
			break;
		}
		cnt++;
		usleep_range(2000, 3000);
	}

	return ret;
}

static int foursemi_parse_chipid(struct foursemi *foursemi)
{
	int ret = -1;
	unsigned char cnt = 0;
	unsigned char reg = 0;
	unsigned char rev_id = 0xff;

	pr_info("enter\n");
	while (cnt < FS_READ_CHIPID_RETRIES) {
		//hardware reset
		ret = foursemi_hw_reset(foursemi);
		if (ret)
			return ret;
		ret = foursemi_read_chipid(foursemi, &reg, FS_FIRST_TRY);
		if (ret < 0) {
			/* Reserve an explicitly described alternate address, never mutate
			 * the primary client's address behind the I2C core's ownership.
			 */
			if (foursemi->bus_i2c == foursemi->i2c &&
			    foursemi->fs3001_i2c_addr != foursemi->i2c->addr) {
				struct i2c_client *alternate;

				alternate = devm_i2c_new_dummy_device(foursemi->dev,
						foursemi->i2c->adapter,
						foursemi->fs3001_i2c_addr);
				if (IS_ERR(alternate))
					return PTR_ERR(alternate);
				foursemi->bus_i2c = alternate;
			}
			ret = foursemi_read_chipid(foursemi, &reg, FS_LAST_TRY);
			if (ret < 0)
				return ret;
		}
		//rev_id
		switch (reg) {
		case FS3001_CHIP_ID:
			ret = foursemi_i2c_read(foursemi, FS_REG_REVID, &rev_id);
			if (ret < 0)
				return ret;
			if (rev_id == FS3001_A1) {
				foursemi->name = FS3001_A1;
				pr_info("FS3001_A1 detected\n");
				return foursemi_haptic_softreset(foursemi);
			} else if (rev_id == FS3001_A2) {
				foursemi->name = FS3001_A2;
				pr_info("FS3001_A2 detected\n");
				return foursemi_haptic_softreset(foursemi);
			} else if (rev_id == FS3001_A3) {
				foursemi->name = FS3001_A3;
				pr_info("FS3001_A3 detected\n");
				return foursemi_haptic_softreset(foursemi);
			} else {
				pr_info("unsupported ef_id = (0x%02X)\n",
					rev_id);
				break;
			}
		default:
			pr_info("unsupported device revision (0x%x)\n", reg);
			break;
		}
		cnt++;

		usleep_range(2000, 3000);
	}

	return -EINVAL;
}

static int foursemi_parse_dt(struct device *dev, struct foursemi *foursemi,
			     struct device_node *np)
{
	unsigned int val = 0;

	pr_info("enter\n");
	//0 should match 0 in <&tlmm 156 0>;
	foursemi->reset_gpio = of_get_named_gpio(np, "reset-gpio", 0);
	if (foursemi->reset_gpio >= 0) {
		pr_info("reset gpio provided ok\n");
	} else {
		pr_err("%s:no reset gpio provided, will not HW reset device\n",
		       FSERROR);
		return foursemi->reset_gpio;
	}
	foursemi->irq_gpio = of_get_named_gpio(np, "irq-gpio", 0);
	if (foursemi->irq_gpio < 0) {
		if (foursemi->irq_gpio != -ENOENT && foursemi->irq_gpio != -ENODATA)
			return foursemi->irq_gpio;
		dev_err(dev, "no irq gpio provided.\n");
		foursemi->IsUsedIRQ = false;
	} else {
		pr_info("irq gpio provided ok.\n");
		foursemi->IsUsedIRQ = true;
	}
	//fs3001_i2c_addr = < 0x34 >;
	foursemi->fs3001_i2c_addr = foursemi->i2c->addr;
	if (of_property_present(np, "fs3001_i2c_addr")) {
		val = of_property_read_u32(np, "fs3001_i2c_addr",
					  &foursemi->fs3001_i2c_addr);
		if (val)
			return val;
		if (foursemi->fs3001_i2c_addr < 0x08 || foursemi->fs3001_i2c_addr > 0x77)
			return -EINVAL;
	}
	return 0;
}

static void foursemi_cleanup(struct foursemi *foursemi)
{
	struct fs3001 *fs3001 = foursemi->fs3001;

	if (fs3001 && fs3001->runtime_ready) {
		fs3001->initializing = false;
		/* Wake sleepers before input unregister waits for an FF upload. */
		WRITE_ONCE(fs3001->stopping, true);
		atomic_set(&fs3001->exit_in_rtp_loop, 1);
		wake_up_all(&fs3001->wait_q);
		wake_up_all(&fs3001->stop_wait_q);
		fs3001_vibrator_unregister(fs3001);
		if (fs3001->input_dev) {
			if (fs3001->input_registered)
				input_unregister_device(fs3001->input_dev);
			else
				input_free_device(fs3001->input_dev);
			fs3001->input_dev = NULL;
			fs3001->input_registered = false;
		}
		if (fs3001->irq >= 0) {
			/* Drain the threaded handler before freeing RTP/work state. */
			devm_free_irq(foursemi->dev, fs3001->irq, fs3001);
			fs3001->irq = -1;
		}
		fs3001_vibrator_cleanup(fs3001);
	}
	i2c_set_clientdata(foursemi->i2c, NULL);
}

static int foursemi_i2c_probe(struct i2c_client *i2c)
{
	// * struct ff_device - force-feedback part of an input device
	// * @upload: Called to upload an new effect into device
	// * @erase: Called to erase an effect from device
	// * @playback: Called to request device to start playing specified effect
	// * @set_gain: Called to set specified gain
	// * @set_autocenter: Called to auto-center device
	// * @destroy: called by input core when parent input device is being
	// *	destroyed
	// * @private: driver-specific data, will be freed automatically
	// * @ffbit: bitmap of force feedback capabilities truly supported by
	// *	device (not emulated like ones in input_dev->ffbit)
	// * @mutex: mutex for serializing access to the device
	// * @max_effects: maximum number of effects supported by device
	// * @effects: pointer to an array of effects currently loaded into device
	// * @effect_owners: array of effect owners; when file handle owning
	// *	an effect gets closed the effect is automatically erased
	// *
	// * Every force-feedback device must implement upload() and playback()
	// * methods; erase() is optional. set_gain() and set_autocenter() need
	// * only be implemented if driver sets up FF_GAIN and FF_AUTOCENTER
	// * bits.
	// *
	// * Note that playback(), set_gain() and set_autocenter() are called with
	// * dev->event_lock spinlock held and interrupts off and thus may not
	// * sleep.
	// struct ff_device {
	//	int (*upload)(struct input_dev *dev, struct ff_effect *effect,
	//		      struct ff_effect *old);
	//	int (*erase)(struct input_dev *dev, int effect_id);
	//
	//	int (*playback)(struct input_dev *dev, int effect_id, int value);
	//	void (*set_gain)(struct input_dev *dev, u16 gain);
	//	void (*set_autocenter)(struct input_dev *dev, u16 magnitude);
	//
	//	void (*destroy)(struct ff_device *);
	//
	//	void *private;
	//
	//	unsigned long ffbit[BITS_TO_LONGS(FF_CNT)];
	//
	//	struct mutex mutex;
	//
	//	int max_effects;
	//	struct ff_effect *effects;
	//	struct file *effect_owners[];
	//};
	struct foursemi *foursemi;
	struct input_dev *input_dev;
	struct device_node *np = i2c->dev.of_node;
	struct ff_device *ff;
	int rc = 0;
	int effect_count_max;
	int ret = -1;
	int irq;
#ifdef ENABLE_PIN_CONTROL
	int i;
#endif

	pr_info("enter\n");
	if (!i2c_check_functionality(i2c->adapter,
				     I2C_FUNC_I2C | I2C_FUNC_SMBUS_BYTE_DATA)) {
		pr_err("%s:check_functionality failed\n", FSERROR);
		return -EIO;
	}

	foursemi = devm_kzalloc(&i2c->dev, sizeof(struct foursemi), GFP_KERNEL);
	if (foursemi == NULL)
		return -ENOMEM;

	//save i2c_client,device to foursemi struct
	foursemi->dev = &i2c->dev;
	foursemi->i2c = i2c;
	foursemi->bus_i2c = i2c;
	foursemi->reset_gpio = -1;
	foursemi->irq_gpio = -1;
	//save foursemi to i2c->dev->driver_data  (Driver data, set and get with dev_set/get_drvdata)
	i2c_set_clientdata(i2c, foursemi);
	//get data from dts
	if (!np) {
		ret = -EINVAL;
		goto err_parse_dt;
	}
	if (np) {
		ret = foursemi_parse_dt(&i2c->dev, foursemi, np);
		if (ret) {
			pr_err("%s:failed to parse device tree node\n",
			       FSERROR);
			goto err_parse_dt;
		}
	}

	foursemi->enable_pin_control = 0;
#ifdef ENABLE_PIN_CONTROL
	/* GPIO-only MediaTek bindings do not supply the Qualcomm pinctrl names. */
	if (of_property_match_string(np, "pinctrl-names", pctl_names[0]) >= 0 ||
	    of_property_match_string(np, "pinctrl-names", pctl_names[1]) >= 0 ||
	    of_property_match_string(np, "pinctrl-names", pctl_names[2]) >= 0) {
		foursemi->foursemi_pinctrl = devm_pinctrl_get(&i2c->dev);
		if (IS_ERR(foursemi->foursemi_pinctrl)) {
			ret = PTR_ERR(foursemi->foursemi_pinctrl);
			goto err_parse_dt;
		}
		for (i = 0; i < ARRAY_SIZE(foursemi->pinctrl_state); i++) {
			struct pinctrl_state *state = pinctrl_lookup_state(
				foursemi->foursemi_pinctrl, pctl_names[i]);

			if (IS_ERR(state)) {
				ret = PTR_ERR(state);
				goto err_parse_dt;
			}
			foursemi->pinctrl_state[i] = state;
		}
		foursemi->enable_pin_control = 1;
		ret = foursemi_set_interrupt(foursemi);
		if (ret)
			goto err_parse_dt;
	}
#endif
	//if not find pin_control or ENABLE_PIN_CONTROL not defined
	//pull it down and set INT as input
	if (!foursemi->enable_pin_control) {
		pr_info("foursemi->enable_pin_control==0\n");
		if (gpio_is_valid(foursemi->reset_gpio)) {
			pr_info("gpio_is_valid(foursemi->reset_gpio)==1\n");
			//will be pull up by foursemi_hw_reset
			ret = devm_gpio_request_one(&i2c->dev,
						    foursemi->reset_gpio,
						    GPIOF_OUT_INIT_LOW,
						    "foursemi_rst");
			if (ret) {
				pr_err("%s:rst request failed\n", FSERROR);
				goto err_reset_gpio_request;
			}
		}
	}
	//irq-gpio = <&tlmm 157 0>;
	if (gpio_is_valid(foursemi->irq_gpio)) {
		pr_info("gpio_is_valid(foursemi->irq_gpio)==1\n");
		ret = devm_gpio_request_one(&i2c->dev, foursemi->irq_gpio,
					    GPIOF_IN, "foursemi_int");
		if (ret) {
			pr_err("%s:int request failed\n", FSERROR);
			goto err_irq_gpio_request;
		}
	}
	//get device id
	ret = foursemi_parse_chipid(foursemi);
	if (ret < 0) {
		pr_err("%s:foursemi parse chipid failed\n", FSERROR);
		goto err_id;
	}
	//alloc fs3001 struct
	if (foursemi->name == FS3001_A1 || foursemi->name == FS3001_A2 ||
	    foursemi->name == FS3001_A3) {
		foursemi->fs3001 = devm_kzalloc(
			&i2c->dev, sizeof(struct fs3001), GFP_KERNEL);
		if (foursemi->fs3001 == NULL) {
			/* GPIOs and allocations belong to this device's devres. */
			ret = -ENOMEM;
			goto err_id;
		}

		//save settings
		foursemi->fs3001->dev = foursemi->dev;
		foursemi->fs3001->i2c = foursemi->bus_i2c;
		foursemi->fs3001->reset_gpio = foursemi->reset_gpio;
		foursemi->fs3001->irq_gpio = foursemi->irq_gpio;
		foursemi->fs3001->isUsedIntn = foursemi->IsUsedIRQ;
		//xxxx_fs3001->gain ? fs3001->level
		foursemi->fs3001->level = 0x80;
		foursemi->fs3001->f0_cali_data = 0x90;
		foursemi->fs3001->osc_cali_data = 0x90;
		foursemi->fs3001->offset = 512;
		foursemi->fs3001->name = foursemi->name;
		ret = fs3001_vibrator_init(foursemi->fs3001);
		if (ret)
			goto err_fs3001_check_qualify;

		//otp?
		ret = fs3001_check_qualify(foursemi->fs3001);
		if (ret <= 0) {
			pr_err("%s:unqualified chip!\n", FSERROR);
			if (!ret)
				ret = -ENODEV;
			goto err_fs3001_check_qualify; //zzzz: remove it for fpga test
		}

		//load fs3001 dts setting to foursemi->fs3001
		if (np) {
			ret = fs3001_parse_dt(&i2c->dev, foursemi->fs3001, np);
			if (ret) {
				pr_err("%s:failed to parse device tree node\n",
				       FSERROR);
				goto err_fs3001_parse_dt;
			}
		}

		//fs3001 reg init
		foursemi->fs3001->initializing = true;
		fs3001_reg_init(foursemi->fs3001);
		if (foursemi->fs3001->init_error) {
			ret = foursemi->fs3001->init_error;
			goto err_fs3001_irq;
		}
		//fs3001 f0 cali setting
		fs3001_f0_cali_setting_init(foursemi->fs3001);
		if (foursemi->fs3001->init_error) {
			ret = foursemi->fs3001->init_error;
			goto err_fs3001_irq;
		}
		//fs3001_haptic_init
		//1:init fs3001->haptic_audio.timer
		//2:init fs3001->haptic_audio.ctr_list(list_head)
		//3:init fs3001->haptic_audio.work
		//4:init fs3001->haptic_audio.lock
		//5:set gain,pwm,cont,brake,trig
		//6:offset
		//7:vbat
		//8:auto brake
		//9:f0 cali
		ret = fs3001_haptic_init(foursemi->fs3001);
		if (foursemi->fs3001->init_error)
			ret = foursemi->fs3001->init_error;
		foursemi->fs3001->initializing = false;
		if (ret < 0)
			goto err_fs3001_irq;
		WRITE_ONCE(foursemi->fs3001->hardware_ready, true);
		/* No interrupt can run until every lock/work/timer is initialized. */
		if (gpio_is_valid(foursemi->fs3001->irq_gpio) &&
		    !(foursemi->fs3001->flags & FS3001_FLAG_SKIP_INTERRUPTS)) {
			irq = gpio_to_irq(foursemi->fs3001->irq_gpio);
			if (irq < 0) {
				ret = irq;
				goto err_fs3001_irq;
			}
			ret = fs3001_interrupt_setup(foursemi->fs3001);
			if (ret)
				goto err_fs3001_irq;
			ret = devm_request_threaded_irq(&i2c->dev, irq, NULL,
					fs3001_irq, IRQF_TRIGGER_FALLING | IRQF_ONESHOT,
					"fs3001", foursemi->fs3001);
			if (ret)
				goto err_fs3001_irq;
			foursemi->fs3001->irq = irq;
		} else {
			foursemi->fs3001->flags |= FS3001_FLAG_SKIP_INTERRUPTS;
			foursemi->fs3001->isUsedIntn = false;
		}
		ret = device_init_wakeup(&i2c->dev, true);
		if (ret)
			goto err_fs3001_irq;
		foursemi->fs3001->wakeup_enabled = true;
		input_dev = input_allocate_device();
		if (!input_dev) {
			ret = -ENOMEM;
			goto err_fs3001_irq;
		}
		input_dev->dev.parent = &i2c->dev;
		//fs3001 input config
		input_dev->name = "fshaptic";
		input_set_drvdata(input_dev, foursemi->fs3001);
		foursemi->fs3001->input_dev = input_dev;
		input_set_capability(input_dev, EV_FF, FF_CONSTANT);
		input_set_capability(input_dev, EV_FF, FF_GAIN);
		input_set_capability(input_dev, EV_FF, FF_PERIODIC);
		input_set_capability(input_dev, EV_FF, FF_CUSTOM);

		if (foursemi->fs3001->effects_count + 1 > FF_EFFECT_COUNT_MAX)
			effect_count_max = foursemi->fs3001->effects_count + 1;
		else
			effect_count_max = FF_EFFECT_COUNT_MAX;

		foursemi->fs3001->ff_slots = devm_kcalloc(&i2c->dev, effect_count_max,
					 sizeof(*foursemi->fs3001->ff_slots), GFP_KERNEL);
		if (!foursemi->fs3001->ff_slots) {
			ret = -ENOMEM;
			goto err_fs3001_irq;
		}
		foursemi->fs3001->ff_slot_count = effect_count_max;
		foursemi->fs3001->ff_active_id = -1;
		rc = input_ff_create(input_dev, effect_count_max);
		if (rc < 0) {
			dev_err(foursemi->fs3001->dev,
				"create FF input device failed, rc=%d\n", rc);
			ret = rc;
			goto err_fs3001_irq;
		} else {
			pr_info("input_ff_create ok, rc=%d\n", rc);
		}

		ff = input_dev->ff;
		ff->upload = fs3001_haptics_upload_effect;
		ff->playback = fs3001_haptics_playback;
		ff->erase = fs3001_haptics_erase;
		ff->set_gain = fs3001_haptics_set_gain;
		rc = input_register_device(input_dev);
		if (rc < 0) {
			pr_err("%s:register input device failed, rc=%d\n",
				       FSERROR, rc);
			ret = rc;
			goto err_fs3001_irq;
		} else {
			pr_info("input_register_device ok, rc=%d\n", rc);
		}
		foursemi->fs3001->input_registered = true;
	} else {
		ret = -ENODEV;
		goto err_parse_dt;
	}

	dev_set_drvdata(&i2c->dev, foursemi);
	/* Publish the user interfaces only after the complete device is ready. */
	ret = fs3001_vibrator_register(foursemi->fs3001);
	if (ret)
		goto err_fs3001_irq;
	/* Only a fully successful probe may queue firmware work. */
	fs3001_ram_work_init(foursemi->fs3001);
	pr_info("probe completed successfully!\n");
	return 0;

err_fs3001_irq:
err_fs3001_parse_dt:
err_fs3001_check_qualify: //for fpga test + //
err_id:
err_irq_gpio_request:
err_reset_gpio_request:
err_parse_dt:
	foursemi_cleanup(foursemi);
	return ret;
}

static void foursemi_i2c_remove(struct i2c_client *i2c)
{
	struct foursemi *foursemi = i2c_get_clientdata(i2c);

	if (foursemi)
		foursemi_cleanup(foursemi);
}

static const struct i2c_device_id foursemi_i2c_id[] = { { FOURSEMI_I2C_NAME,
							  0 },
							{} };

MODULE_DEVICE_TABLE(i2c, foursemi_i2c_id);
static const struct of_device_id foursemi_dt_match[] = {
	{ .compatible = "foursemi,fshaptic" },
	{},
};
static struct i2c_driver foursemi_i2c_driver = {
	.driver =
		{
			//yyyy_search 38980991 in doc
			.name = FOURSEMI_I2C_NAME,
			.owner = THIS_MODULE,
			.of_match_table = of_match_ptr(
				foursemi_dt_match), //match with dts "compatible"
		},
	.probe = foursemi_i2c_probe,
	.remove = foursemi_i2c_remove,
	.id_table = foursemi_i2c_id,
};

static int __init foursemi_i2c_init(void)
{
	int ret = 0;

	pr_info("foursemi driver version %s\n", FOURSEMI_DRIVER_VERSION);
	//add i2c driver
	ret = i2c_add_driver(&foursemi_i2c_driver);
	if (ret) {
		pr_err("%s:fail to add foursemi device into i2c\n", FSERROR);
		return ret;
	}

	return 0;
}
module_init(foursemi_i2c_init);

static void __exit foursemi_i2c_exit(void)
{
	//delete i2c driver
	i2c_del_driver(&foursemi_i2c_driver);
}

module_exit(foursemi_i2c_exit);

MODULE_DESCRIPTION("Foursemi Haptic Driver");
MODULE_LICENSE("GPL");
