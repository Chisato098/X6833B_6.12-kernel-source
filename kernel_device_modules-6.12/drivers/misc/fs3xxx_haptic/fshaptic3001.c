#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/i2c.h>
#include <linux/of_gpio.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/firmware.h>
#include <linux/slab.h>
#include <linux/version.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/debugfs.h>
#include <linux/miscdevice.h>
#include <asm/uaccess.h>
#include <linux/syscalls.h>
#include <linux/power_supply.h>
#include <linux/pm_qos.h>
#include <sound/core.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/control.h>
#include <sound/soc.h>
#include <linux/vmalloc.h>
#include <linux/proc_fs.h>
#include <linux/mman.h>
#include "fshaptic3001_reg.h"
#include "fshaptic3001.h"
#include "fshaptic.h"
#include "fs3001_firmware.h"
#include "fs3001_calibration.h"
#include "fs3001_audio.h"
#include "fs3001_bootargs.h"
#include "fs3001_control.h"

static unsigned char ERROR_CODE = 0xFF;
static char *FSERROR = "FSERROR";
static char *FSREAD = "FSREAD";
static char *FSWRITE = "FSWRITE";
static char *FSWRITEBULK = "FSWRITEBULK";
struct fs3001_diagnostic_state {
	bool valid;
	u8 interrupt, analog, software, sar;
};
static int fs3001_haptic_diagnostic_sequence(struct fs3001 *fs,
					   struct fs3001_diagnostic_state *saved);
static int fs3001_haptic_diagnostic_restore(struct fs3001 *fs,
					  const struct fs3001_diagnostic_state *saved);
static int fs3001_haptic_sar_sample(struct fs3001 *fs, u8 capture, unsigned int *sample);
static int fs3001_haptic_offset_calibration(struct fs3001 *fs3001);
//zzzz static void fs3001_haptic_duration_ram_play_config(struct fs3001 *fs3001,int duration);

static char *fs3001_ram_name = "fs3001_haptic.bin";
/* Exact filename table from the pinned X6833B stock module, not Xiaomi effects.
 * Firmware contents remain external, supplied by the owner's stock installation.
 */
static const char fs3001_rtp_name[][FS3001_RTP_NAME_MAX] = {
	"fs3001_osc_rtp_12K_10s.bin",
	"fs3001_1.bin",
	"fs3001_2.bin",
};

static int wf_repeat[8] = { 1, 2, 4, 8, 16, 32, 64, 128 };

void fs3001_debug_message(struct fs3001 *fs3001, const char *p_char)
{
	if (fs3001->fs3001_debug_enable) {
		pr_info("%s", p_char);
	}
}

static void pm_qos_enable(struct fs3001 *fs3001, bool b_enable)
{
	/* RTP and calibration may overlap; neither owns another device's request. */
	mutex_lock(&fs3001->qos_lock);
	if (b_enable && !READ_ONCE(fs3001->stopping)) {
		if (!fs3001->qos_users++)
			cpu_latency_qos_add_request(&fs3001->qos_request,
						    fs3001->Qos_time);
	} else if (!b_enable && fs3001->qos_users && !--fs3001->qos_users) {
		cpu_latency_qos_remove_request(&fs3001->qos_request);
	}
	mutex_unlock(&fs3001->qos_lock);
}

//fs3001 i2c write/read
static unsigned char pow2(unsigned char value)
{
	unsigned char ret = 1;
	int i = 0;

	for (i = 0; i < value; i++) {
		ret = ret * 2;
	}

	return ret;
}

static unsigned char util_get_bit(unsigned char value, int i_pos)
{
	return ((value >> i_pos) & 1);
}

static unsigned char util_get_bits(unsigned char value, int i_start, int i_stop)
{
	if (i_start < i_stop || (i_start - i_stop + 1) > 8) {
		pr_err("%s:i_start=%d,i_stop=%d\n", FSERROR, i_start, i_stop);
		return ERROR_CODE;
	}
	return ((value >> i_stop) & (pow2(i_start - i_stop + 1) - 1));
}

static int fs3001_i2c_write(struct fs3001 *fs3001, unsigned char reg_addr,
			    unsigned char reg_data)
{
	int ret = -1;
	unsigned char cnt = 0;

	while (cnt < FS3001_I2C_RETRIES) {
		ret = i2c_smbus_write_byte_data(fs3001->i2c, reg_addr,
						reg_data);
		if (ret < 0) {
			pr_err("%s:i2c_write addr=0x%02X, data=0x%02X, cnt=%d, error=%d\n",
			       FSERROR, reg_addr, reg_data, cnt, ret);
		} else {
			if (fs3001->fs3001_debug_enable)
				pr_info("%s,addr=0x%02X, data=0x%02X\n",
					FSWRITE, reg_addr, reg_data);
			break;
		}
		cnt++;
		usleep_range(FS3001_I2C_RETRY_DELAY * 1000,
			     FS3001_I2C_RETRY_DELAY * 1000 + 500);
	}
	/* Preserve the first probe-programming failure across legacy void helpers. */
	if (ret < 0 && fs3001->initializing && !fs3001->init_error)
		fs3001->init_error = ret;
	return ret;
}

static int fs3001_i2c_read(struct fs3001 *fs3001, unsigned char reg_addr,
			   unsigned char *reg_data)
{
	int ret = -1;
	unsigned char cnt = 0;

	while (cnt < FS3001_I2C_RETRIES) {
		ret = i2c_smbus_read_byte_data(fs3001->i2c, reg_addr);
		if (ret < 0) {
			pr_err("%s:i2c_read addr=0x%02X, cnt=%d error=%d\n",
			       FSERROR, reg_addr, cnt, ret);
		} else {
			*reg_data = ret;
			if (fs3001->fs3001_debug_enable)
				pr_info("%s,addr=0x%02X, data=0x%02X\n", FSREAD,
					reg_addr, ret);
			break;
		}
		cnt++;
		usleep_range(FS3001_I2C_RETRY_DELAY * 1000,
			     FS3001_I2C_RETRY_DELAY * 1000 + 500);
	}
	if (ret < 0 && fs3001->initializing && !fs3001->init_error)
		fs3001->init_error = ret;
	return ret < 0 ? ret : 0;
}

static int fs3001_i2c_writes(struct fs3001 *fs3001, unsigned char reg_addr,
			     const unsigned char *buf, unsigned int len)
{
	char str[300];
	int ret = -1;
	unsigned char *data = NULL;
	const struct i2c_adapter_quirks *quirks = fs3001->i2c->adapter->quirks;

	if (!buf || !len || len > U16_MAX - 1)
		return -EINVAL;
	if (quirks && quirks->max_write_len && len + 1 > quirks->max_write_len)
		return -EMSGSIZE;

	data = kmalloc(len + 1, GFP_KERNEL);
	if (data == NULL) {
		pr_err("%s:can not allocate memory\n", FSERROR);
		return -ENOMEM;
	}
	data[0] = reg_addr;
	memcpy(&data[1], buf, len);
	ret = i2c_master_send(fs3001->i2c, data, len + 1);
	if (ret != len + 1) {
		pr_err("%s:i2c master send error\n", FSERROR);
		if (ret >= 0)
			ret = -EIO;
	} else {
		ret = 0;
		sprintf(str, "%s,%s,addr=0x%02X, data=[%d]\n", __func__,
			FSWRITEBULK, reg_addr, len);
		fs3001_debug_message(fs3001, str);
	}
	kfree(data);
	return ret;
}

static int fs3001_i2c_write_bits_1(struct fs3001 *fs3001,
				   unsigned char reg_addr,
				   unsigned char reg_data,
				   unsigned char i_start, unsigned char i_stop)
{
	int ret = -1;
	unsigned char reg_val = 0;
	unsigned char t = 0;

	if (i_start < i_stop || (i_start - i_stop + 1) > 8) {
		pr_err("%s:i_start=%d,i_stop=%d\n", FSERROR, i_start, i_stop);
		return ret;
	}

	ret = fs3001_i2c_read(fs3001, reg_addr, &reg_val);
	if (ret < 0) {
		pr_err("%s:ret=%d\n", FSERROR, ret);
		return ret;
	}
	t = ~((pow2(i_start - i_stop + 1) - 1) << i_stop);
	reg_val = (reg_val & t) | (reg_data << i_stop);
	ret = fs3001_i2c_write(fs3001, reg_addr, reg_val);
	if (ret < 0) {
		pr_err("%s:ret=%d\n", FSERROR, ret);
		return ret;
	}
	return 0;
}

/* Two-register controls publish their software value only after both writes.
 * A failed write may have reached the chip: restore both saved bytes, and stop
 * trusting RAM/playback state if that recovery itself cannot be confirmed.
 */
static int fs3001_write_pair(struct fs3001 *fs, u8 first, u8 first_value,
			     u8 second, u8 second_value)
{
	u8 saved_first, saved_second;
	int result, cleanup;

	result = fs3001_i2c_read(fs, first, &saved_first);
	if (!result)
		result = fs3001_i2c_read(fs, second, &saved_second);
	if (result)
		return result;
	result = fs3001_i2c_write(fs, first, first_value);
	if (!result)
		result = fs3001_i2c_write(fs, second, second_value);
	if (!result)
		return 0;
	cleanup = fs3001_i2c_write(fs, first, saved_first);
	if (fs3001_i2c_write(fs, second, saved_second) || cleanup)
		fs->ram_init = 0;
	return result;
}

static unsigned char fs3001_i2c_read_bits(struct fs3001 *fs3001,
					  unsigned char reg_addr, int i_start,
					  int i_stop)
{
	int ret = -1;
	unsigned char reg_val = 0;

	if (i_start < i_stop || (i_start - i_stop + 1) > 8) {
		pr_err("%s:i_start=%d,i_stop=%d\n", FSERROR, i_start, i_stop);
		return ERROR_CODE;
	}

	ret = fs3001_i2c_read(fs3001, reg_addr, &reg_val);
	if (ret < 0) {
		return ERROR_CODE;
	}

	return util_get_bits(reg_val, i_start, i_stop);
}

/*
unsigned char fs3001_haptic_rtp_get_fifo_afs(struct fs3001 *fs3001)
{
	unsigned char ret = 0;
	unsigned char reg_val = 0;

	sprintf(str,"%s,enter\n",__func__);
	fs3001_debug_message(fs3001,str);
	fs3001_i2c_read(fs3001, FS3001_INTSTAT2, &reg_val);
	reg_val &= FS3001_INTSTAT2_MASK_B1_AF;
	ret = (reg_val >> 1) & 0x1;
	return ret;
}*/

unsigned char fs3001_haptic_rtp_get_fifo_afs_0xAF(struct fs3001 *fs3001)
{
	char str[300];
	unsigned char reg_val = 0;

	sprintf(str, "%s,enter\n", __func__);
	fs3001_debug_message(fs3001, str);
	reg_val = fs3001_i2c_read_bits(fs3001, FS3001_INTSTATR2, 1, 1);
	return reg_val;
}

//rtp
int fs3001_haptic_set_rtp_aei(struct fs3001 *fs3001, bool flag)
{
	pr_info("enter flag=%d\n", flag);
	if (flag) {
		return fs3001_i2c_write_bits_1(fs3001, FS3001_INTMASK2, 0, 0, 0);
	} else {
		return fs3001_i2c_write_bits_1(fs3001, FS3001_INTMASK2, 1, 0, 0);
	}
}

int fs3001_parse_dt(struct device *dev, struct fs3001 *fs3001,
		    struct device_node *np)
{
	char str[300];
	unsigned int val = 0;
	unsigned int reg_inits[10];
	unsigned int duration_time[3];
	unsigned int rtp_time[FS3001_RTP_MAX_DEFAULT];
	struct qti_hap_config *config = &fs3001->config;
	struct device_node *child_node;
	struct qti_hap_effect *effect;
	int rc = 0, tmp = 0, i = 0, j;

	pr_info("enter\n");

	//fs3001_f0_ref
	val = of_property_read_u32(np, "fs3001_f0_ref",
				   &fs3001->dts_info.fs3001_f0_ref);
	if (val != 0) {
		pr_err("%s:fs3001_f0_ref not found\n", FSERROR);
		fs3001->dts_info.fs3001_f0_ref = FS3001_F0_REF_DEFAULT;
	} else {
		sprintf(str, "%s, fs3001_f0_ref=%d\n", __func__,
			fs3001->dts_info.fs3001_f0_ref);
		fs3001_debug_message(fs3001, str);
	}

	//fs3001_auto_brake
	val = of_property_read_u32(np, "fs3001_auto_brake",
				   &fs3001->dts_info.fs3001_auto_brake);
	if (val != 0) {
		pr_err("%s:fs3001_auto_brake not found\n", FSERROR);
		fs3001->dts_info.fs3001_auto_brake = FS3001_AUTO_BRAKE_DISABLE;
	} else {
		sprintf(str, "%s, fs3001_auto_brake=%d\n", __func__,
			fs3001->dts_info.fs3001_auto_brake);
		fs3001_debug_message(fs3001, str);
	}

	//fs3001_f0_cali_mode
	val = of_property_read_u32(np, "fs3001_f0_cali_mode",
				   &fs3001->dts_info.fs3001_f0_cali_mode);
	if (val != 0) {
		pr_err("%s:fs3001_f0_cali_mode not found\n", FSERROR);
		fs3001->dts_info.fs3001_f0_cali_mode = FS3001_F0_CALI_MODE_AUTO;
	} else {
		sprintf(str, "%s, fs3001_f0_cali_mode=%d\n", __func__,
			fs3001->dts_info.fs3001_f0_cali_mode);
		fs3001_debug_message(fs3001, str);
	}

	//fs3001_cont_drv1_lvl
	val = of_property_read_u32(np, "fs3001_cont_drv1_lvl",
				   &fs3001->dts_info.fs3001_cont_drv1_lvl);
	if (val != 0) {
		pr_err("%s:fs3001_cont_drv1_lvl not found\n", FSERROR);
		fs3001->dts_info.fs3001_cont_drv1_lvl =
			FS3001_CONT_DRV1_LVL_DEFAULT;
	} else {
		sprintf(str, "%s, fs3001_cont_drv1_lvl=%d\n", __func__,
			fs3001->dts_info.fs3001_cont_drv1_lvl);
		fs3001_debug_message(fs3001, str);
	}

	//fs3001_cont_drv2_lvl
	val = of_property_read_u32(np, "fs3001_cont_drv2_lvl",
				   &fs3001->dts_info.fs3001_cont_drv2_lvl);
	if (val != 0) {
		pr_err("%s:fs3001_cont_drv2_lvl not found\n", FSERROR);
		fs3001->dts_info.fs3001_cont_drv2_lvl =
			FS3001_CONT_DRV2_LVL_DEFAULT;
	} else {
		sprintf(str, "%s, fs3001_cont_drv2_lvl=%d\n", __func__,
			fs3001->dts_info.fs3001_cont_drv2_lvl);
		fs3001_debug_message(fs3001, str);
	}

	//fs3001_cont_drv1_time
	val = of_property_read_u32(np, "fs3001_cont_drv1_time",
				   &fs3001->dts_info.fs3001_cont_drv1_time);
	if (val != 0) {
		pr_err("%s:fs3001_cont_drv1_time not found\n", FSERROR);
		fs3001->dts_info.fs3001_cont_drv1_time =
			FS3001_CONT_DRV1_TIME_DEFAULT;
	} else {
		sprintf(str, "%s, fs3001_cont_drv1_time = %d\n", __func__,
			fs3001->dts_info.fs3001_cont_drv1_time);
		fs3001_debug_message(fs3001, str);
	}

	//fs3001_cont_drv2_time
	val = of_property_read_u32(np, "fs3001_cont_drv2_time",
				   &fs3001->dts_info.fs3001_cont_drv2_time);
	if (val != 0) {
		pr_err("%s:fs3001_cont_drv2_time not found\n", FSERROR);
		fs3001->dts_info.fs3001_cont_drv2_time =
			FS3001_CONT_DRV2_TIME_DEFAULT;
	} else {
		sprintf(str, "%s, fs3001_cont_drv2_time = %d\n", __func__,
			fs3001->dts_info.fs3001_cont_drv2_time);
		fs3001_debug_message(fs3001, str);
	}

	//fs3001_cont_1_period
	val = of_property_read_u32(np, "fs3001_cont_1_period",
				   &fs3001->dts_info.fs3001_cont_1_period);
	if (val != 0) {
		pr_err("%s:fs3001_cont_1_period not found\n", FSERROR);
		fs3001->dts_info.fs3001_cont_1_period =
			FS3001_CONT_1_PERIOD_DEFAULT;
	} else {
		sprintf(str, "%s, fs3001_cont_1_period=%d\n", __func__,
			fs3001->dts_info.fs3001_cont_1_period);
		fs3001_debug_message(fs3001, str);
	}

	//fs3001_brk_slopeth
	val = of_property_read_u32(np, "fs3001_brk_slopeth",
				   &fs3001->dts_info.fs3001_brk_slopeth);
	if (val != 0) {
		pr_err("%s:fs3001_brk_slopeth not found\n", FSERROR);
		fs3001->dts_info.fs3001_brk_slopeth =
			FS3001_BRK_SLOPETH_DEFAULT;
	} else {
		sprintf(str, "%s, fs3001_brk_slopeth=%d\n", __func__,
			fs3001->dts_info.fs3001_brk_slopeth);
		fs3001_debug_message(fs3001, str);
	}

	//fs3001_brk_gain
	val = of_property_read_u32(np, "fs3001_brk_gain",
				   &fs3001->dts_info.fs3001_brk_gain);
	if (val != 0) {
		pr_err("%s:fs3001_brk_gain not found\n", FSERROR);
		fs3001->dts_info.fs3001_brk_gain = FS3001_BRK_GAIN_DEFAULT;
	} else {
		sprintf(str, "%s, fs3001_brk_gain = %d\n", __func__,
			fs3001->dts_info.fs3001_brk_gain);
		fs3001_debug_message(fs3001, str);
	}

	//fs3001_brk_times
	val = of_property_read_u32(np, "fs3001_brk_times",
				   &fs3001->dts_info.fs3001_brk_times);
	if (val != 0) {
		pr_err("%s:fs3001_brk_times not found\n", FSERROR);
		fs3001->dts_info.fs3001_brk_times = FS3001_BRK_TIMES_DEFAULT;
	} else {
		sprintf(str, "%s, fs3001_brk_times = %d\n", __func__,
			fs3001->dts_info.fs3001_brk_times);
		fs3001_debug_message(fs3001, str);
	}

	//fs3001_brk_noise_gate
	val = of_property_read_u32(np, "fs3001_brk_noise_gate",
				   &fs3001->dts_info.fs3001_brk_noise_gate);
	if (val != 0) {
		pr_err("%s:fs3001_brk_noise_gate not found\n", FSERROR);
		fs3001->dts_info.fs3001_brk_noise_gate =
			FS3001_BRK_NOISE_GATE_DEFAULT;
	} else {
		sprintf(str, "%s, fs3001_brk_noise_gate = %d\n", __func__,
			fs3001->dts_info.fs3001_brk_noise_gate);
		fs3001_debug_message(fs3001, str);
	}

	//fs3001_brk_1_period
	val = of_property_read_u32(np, "fs3001_brk_1_period",
				   &fs3001->dts_info.fs3001_brk_1_period);
	if (val != 0) {
		pr_err("%s:fs3001_brk_1_period not found\n", FSERROR);
		fs3001->dts_info.fs3001_brk_1_period =
			FS3001_BRK_1_PERIOD_DEFAULT;
	} else {
		sprintf(str, "%s, fs3001_brk_1_period = %d\n", __func__,
			fs3001->dts_info.fs3001_brk_1_period);
		fs3001_debug_message(fs3001, str);
	}

	//fs3001_brk_pgagain
	val = of_property_read_u32(np, "fs3001_brk_pgagain",
				   &fs3001->dts_info.fs3001_brk_pgagain);
	if (val != 0) {
		pr_err("%s:fs3001_brk_pgagain not found\n", FSERROR);
		fs3001->dts_info.fs3001_brk_pgagain =
			FS3001_BRK_PGAGAIN_DEFAULT;
	} else {
		sprintf(str, "%s, fs3001_brk_pgagain = %d\n", __func__,
			fs3001->dts_info.fs3001_brk_pgagain);
		fs3001_debug_message(fs3001, str);
	}

	//fs3001_brk_margin
	val = of_property_read_u32(np, "fs3001_brk_margin",
				   &fs3001->dts_info.fs3001_brk_margin);
	if (val != 0) {
		pr_err("%s:fs3001_brk_margin not found\n", FSERROR);
		fs3001->dts_info.fs3001_brk_margin = FS3001_BRK_MARGIN_DEFAULT;
	} else {
		sprintf(str, "%s, fs3001_brk_margin = %d\n", __func__,
			fs3001->dts_info.fs3001_brk_margin);
		fs3001_debug_message(fs3001, str);
	}

	//fs3001_play_ram_srate
	val = of_property_read_u32(np, "fs3001_play_ram_srate",
				   &fs3001->dts_info.fs3001_play_ram_srate);
	if (val != 0) {
		pr_err("%s:fs3001_play_ram_srate not found\n", FSERROR);
		fs3001->dts_info.fs3001_play_ram_srate =
			FS3001_PLAY_RAM_SRATE_DEFAULT;
	} else {
		sprintf(str, "%s, fs3001_play_ram_srate = %d\n", __func__,
			fs3001->dts_info.fs3001_play_ram_srate);
		fs3001_debug_message(fs3001, str);
	}

	//fs3001_play_rtp_srate
	val = of_property_read_u32(np, "fs3001_play_rtp_srate",
				   &fs3001->dts_info.fs3001_play_rtp_srate);
	if (val != 0) {
		pr_err("%s:fs3001_play_rtp_srate not found\n", FSERROR);
		fs3001->dts_info.fs3001_play_rtp_srate =
			FS3001_PLAY_RTP_SRATE_DEFAULT;
	} else {
		sprintf(str, "%s,fs3001_play_rtp_srate = %d\n", __func__,
			fs3001->dts_info.fs3001_play_rtp_srate);
		fs3001_debug_message(fs3001, str);
	}

	//	fs3001_default_vib_mode
	val = of_property_read_u32(np, "fs3001_default_vib_mode",
				   &fs3001->dts_info.fs3001_default_vib_mode);
	if (val != 0) {
		pr_err("%s:fs3001_default_vib_mode not found\n", FSERROR);
		fs3001->dts_info.fs3001_default_vib_mode =
			FS3001_DEFAULT_VIB_MODE;
	} else {
		sprintf(str, "%s,fs3001_default_vib_mode=%d\n", __func__,
			fs3001->dts_info.fs3001_default_vib_mode);
		fs3001_debug_message(fs3001, str);
	}

	//	fs3001_vbat_mode
	val = of_property_read_u32(np, "fs3001_vbat_mode",
				   &fs3001->dts_info.fs3001_vbat_mode);
	if (val != 0) {
		pr_err("%s:fs3001_vbat_mode not found\n", FSERROR);
		fs3001->dts_info.fs3001_vbat_mode = FS3001_VBAT_MODE_DEFAULT;
	} else {
		sprintf(str, "%s,fs3001_vbat_mode = %d\n", __func__,
			fs3001->dts_info.fs3001_vbat_mode);
		fs3001_debug_message(fs3001, str);
	}

	// fs3001_lk_f0_cali
	val = of_property_read_u32(np, "fs3001_lk_f0_cali",
				   &fs3001->dts_info.fs3001_lk_f0_cali);
	if (val != 0) {
		pr_err("%s:fs3001_lk_f0_cali not found\n", FSERROR);
		fs3001->dts_info.fs3001_lk_f0_cali = FS3001_LK_F0_CALI_DEFAULT;
	} else {
		sprintf(str, "%s,fs3001_lk_f0_cali = 0x%02x\n", __func__,
			fs3001->dts_info.fs3001_lk_f0_cali);
		fs3001_debug_message(fs3001, str);
	}

	//	fs3001_bypass_system_gain
	val = of_property_read_u32(np, "fs3001_bypass_system_gain",
				   &fs3001->dts_info.fs3001_bypass_system_gain);
	if (val != 0) {
		pr_err("%s:fs3001_bypass_system_gain not found\n", FSERROR);
		fs3001->dts_info.fs3001_bypass_system_gain =
			FS3001_BYPASS_SYSTEM_GAIN_DEFAULT;
	} else {
		sprintf(str, "%s,fs3001_bypass_system_gain=%d\n", __func__,
			fs3001->dts_info.fs3001_bypass_system_gain);
		fs3001_debug_message(fs3001, str);
	}

	//	fs3001_f0_cali_data_mode
	val = of_property_read_u32(np, "fs3001_f0_cali_data_mode",
				   &fs3001->dts_info.fs3001_f0_cali_data_mode);
	if (val != 0) {
		pr_err("%s:fs3001_f0_cali_data_mode not found\n", FSERROR);
		fs3001->dts_info.fs3001_f0_cali_data_mode =
			FS3001_F0_CALI_DATA_MODE_DEFAULT;
	} else {
		sprintf(str, "%s,fs3001_f0_cali_data_mode=%d\n", __func__,
			fs3001->dts_info.fs3001_f0_cali_data_mode);
		fs3001_debug_message(fs3001, str);
	}

	//	fs3001_lr_pgagain
	val = of_property_read_u32(np, "fs3001_lr_pgagain",
				   &fs3001->dts_info.fs3001_lr_pgagain);
	if (val != 0) {
		pr_err("%s:fs3001_lr_pgagain not found\n", FSERROR);
		fs3001->dts_info.fs3001_lr_pgagain = FS3001_LR_PGAGAIN_DEFAULT;
	} else {
		sprintf(str, "%s,fs3001_lr_pgagain=%d\n", __func__,
			fs3001->dts_info.fs3001_lr_pgagain);
		fs3001_debug_message(fs3001, str);
	}

	//fs3001_duration_time = < 30 60 90>;
	val = of_property_read_u32_array(np, "fs3001_duration_time",
					 duration_time,
					 ARRAY_SIZE(duration_time));
	if (val != 0) {
		pr_err("%s:fs3001_duration_time not found\n", FSERROR);
		for (i = 0; i < ARRAY_SIZE(duration_time); i++) {
			duration_time[i] = FS3001_DURATION_TIME_DEFAULT * i +
					   FS3001_DURATION_TIME_DEFAULT;
		}
	} else {
		for (i = 0; i < ARRAY_SIZE(duration_time); i++) {
			sprintf(str, "%s,fs3001_duration_time[%d]=0x%x\n",
				__func__, i, duration_time[i]);
			fs3001_debug_message(fs3001, str);
		}
	}
	memcpy(fs3001->dts_info.fs3001_duration_time, duration_time,
	       sizeof(duration_time));

	//fs3001_reg_inits = < 0x5f0001 0x5f3411 0x5f7080 >;
	val = of_property_read_u32_array(np, "fs3001_reg_inits", reg_inits,
					 ARRAY_SIZE(reg_inits));
	if (val != 0) {
		pr_err("%s:fs3001_reg_inits not found\n", FSERROR);
		for (i = 0; i < ARRAY_SIZE(reg_inits); i++) {
			reg_inits[i] = FS3001_REG_INITS_DEFAULT;
		}
	} else {
		for (i = 0; i < ARRAY_SIZE(reg_inits); i++) {
			if (reg_inits[i] != FS3001_REG_INITS_DEFAULT) {
				sprintf(str, "%s,reg_inits[%d]=0x%x\n",
					__func__, i, reg_inits[i]);
				fs3001_debug_message(fs3001, str);
			}
		}
	}
	memcpy(fs3001->dts_info.fs3001_reg_inits, reg_inits, sizeof(reg_inits));
	for (i = 0; i < ARRAY_SIZE(reg_inits); i++) {
		u32 last = (reg_inits[i] >> 8) & 0xf;
		u32 width_minus_one = (reg_inits[i] >> 12) & 0xf;

		if (reg_inits[i] == FS3001_REG_INITS_DEFAULT)
			continue;
		if (reg_inits[i] > 0xffffff || last > 7 || last + width_minus_one > 7)
			return -EINVAL;
	}

	//	fs3001_rtp_id_boundary
	val = of_property_read_u32(np, "fs3001_rtp_id_boundary",
				   &fs3001->dts_info.fs3001_rtp_id_boundary);
	if (val != 0) {
		pr_err("%s:fs3001_rtp_id_boundary not found\n", FSERROR);
		fs3001->dts_info.fs3001_rtp_id_boundary =
			FS3001_RTP_ID_BOUNDARY_DEFAULT;
	} else {
		sprintf(str, "%s,fs3001_rtp_id_boundary = %d\n", __func__,
			fs3001->dts_info.fs3001_rtp_id_boundary);
		fs3001_debug_message(fs3001, str);
	}

	//	fs3001_rtp_max
	val = of_property_read_u32(np, "fs3001_rtp_max",
				   &fs3001->dts_info.fs3001_rtp_max);
	if (val != 0) {
		pr_err("%s:fs3001_rtp_max not found\n", FSERROR);
		fs3001->dts_info.fs3001_rtp_max = FS3001_RTP_MAX_DEFAULT - 1;
	} else {
		sprintf(str, "%s,fs3001_rtp_max = %d\n", __func__,
			fs3001->dts_info.fs3001_rtp_max);
		fs3001_debug_message(fs3001, str);
	}

	//fs3001_rtp_time
	if (of_property_present(np, "fs3001_rtp_time") &&
	    of_property_count_u32_elems(np, "fs3001_rtp_time") != ARRAY_SIZE(rtp_time))
		return -EINVAL;
	val = of_property_read_u32_array(np, "fs3001_rtp_time", rtp_time,
					 ARRAY_SIZE(rtp_time));
	if (val != 0) {
		pr_err("%s:fs3001_rtp_time not found\n", FSERROR);
		for (i = 0; i < ARRAY_SIZE(rtp_time); i++) {
			rtp_time[i] = FS3001_RTP_TIME_DEFAULT;
		}
	} else {
		/* X6833B V908 gives the entry count (3) with three durations.
		 * FF uses a zero-based inclusive limit. Retain smaller ID limits.
		 */
		if (fs3001->dts_info.fs3001_rtp_max == ARRAY_SIZE(rtp_time))
			fs3001->dts_info.fs3001_rtp_max--;
		sprintf(str, "%s,fs3001_rtp_time number = %d\n", __func__,
			(int)ARRAY_SIZE(rtp_time));
		fs3001_debug_message(fs3001, str);
	}
	memcpy(fs3001->dts_info.fs3001_rtp_time, rtp_time, sizeof(rtp_time));
	if (fs3001->dts_info.fs3001_f0_cali_data_mode > FS3001_F0_CALI_DATA_DTS_MODE)
		return -EINVAL;
	if (fs3001->dts_info.fs3001_f0_cali_data_mode == FS3001_F0_CALI_DATA_DTS_MODE &&
	    fs3001->dts_info.fs3001_lk_f0_cali > U8_MAX)
		return -ERANGE;
	if (!fs3001->dts_info.fs3001_f0_ref ||
	    fs3001->dts_info.fs3001_rtp_max >= ARRAY_SIZE(rtp_time) ||
	    fs3001->dts_info.fs3001_rtp_id_boundary > fs3001->dts_info.fs3001_rtp_max)
		return -EINVAL;
	if (fs3001->dts_info.fs3001_f0_ref > FS3001_BASE_FRE * 10 ||
	    FS3001_BASE_FRE * 10 / fs3001->dts_info.fs3001_f0_ref > U16_MAX)
		return -ERANGE;
	for (i = 0; i < ARRAY_SIZE(rtp_time); i++)
		if (rtp_time[i] > S16_MAX)
			return -ERANGE;

	//xxxx_play_rate_us(not find it in dts)
	config->play_rate_us = HAP_PLAY_RATE_US_DEFAULT;
	rc = of_property_read_u32(np, "qcom,play-rate-us", &tmp);
	if (!rc) {
		config->play_rate_us = (tmp >= HAP_PLAY_RATE_US_MAX) ?
					       HAP_PLAY_RATE_US_MAX :
					       tmp;
		pr_err("%s:qcom,play-rate-us not found,use default value=%d\n",
		       FSERROR, config->play_rate_us);
	} else {
		sprintf(str, "%s,qcom,play-rate-us = %d\n", __func__, tmp);
		fs3001_debug_message(fs3001, str);
	}

	//4 related struct£¬3 need to alloc space(predefined,constantÖÐ and pattern¡¾alloc in next code¡¿£¬and pattern in predefined[alloc space in for_each_available_child_of_node])
	//struct qti_hap_config config;
	//struct qti_hap_play_info play;
	//struct qti_hap_effect *predefined;
	//struct qti_hap_effect constant;

	//local variable: qti_hap_config *config = &fs3001->config;
	//local variable: effect = &fs3001->predefined[i++];
	//save common value in config(for example:config->play_rate_us£¬read "qcom,play-rate-us" in dts£¬no config->vmax_mv value in dts;so)ýµ
	//effect pointer array(same as fs3001->config)   effect->vmax_mv = config->vmax_mv; the operation is no effect,get the value qcom,wf-vmax-mv in dts
	fs3001->constant.pattern = devm_kcalloc(
		fs3001->dev, HAP_WAVEFORM_BUFFER_MAX, sizeof(u8), GFP_KERNEL);
	if (!fs3001->constant.pattern)
		return -ENOMEM;

	tmp = of_get_available_child_count(np);
	if (tmp >= FF_MAX_EFFECTS)
		return -E2BIG;
	//devm_kcalloc alloc tmp size of sizeof(*fs3001->predefined)
	fs3001->predefined = devm_kcalloc(
		fs3001->dev, tmp, sizeof(*fs3001->predefined), GFP_KERNEL);
	if (!fs3001->predefined)
		return -ENOMEM;

	fs3001->effects_count = tmp;
	pr_info("fs3001->effects_count=%d\n", fs3001->effects_count);
	i = 0;
	for_each_available_child_of_node (np, child_node) {
		effect = &fs3001->predefined[i++];
		//qcom,effect-id = <0>;
		rc = of_property_read_u32(child_node, "qcom,effect-id",
					  &effect->id);
		if (rc || effect->id != i - 1) {
			rc = -EINVAL;
			goto err_child;
		} else {
			sprintf(str, "%s,effect_id: %d\n", __func__,
				effect->id);
			fs3001_debug_message(fs3001, str);
		}

		//qcom,wf-vmax-mv = <3600>;
		effect->vmax_mv = config->vmax_mv;
		rc = of_property_read_u32(child_node, "qcom,wf-vmax-mv", &tmp);
		if (rc != 0)
			pr_err("%s:Read qcom,wf-vmax-mv failed !\n", FSERROR);
		else {
			effect->vmax_mv = tmp;
			sprintf(str, "%s,effect->vmax_mv =%d \n", __func__,
				effect->vmax_mv);
			fs3001_debug_message(fs3001, str);
		}

		//get qcom,wf-pattern = [3e 3e] number
		rc = of_property_count_elems_of_size(
			child_node, "qcom,wf-pattern", sizeof(u8));
		if (rc <= 0 || rc > HAP_WAVEFORM_BUFFER_MAX) {
			rc = -EINVAL;
			goto err_child;
		}
		if (rc < 0) {
			pr_err("%s:Count qcom,wf-pattern property failed !\n",
			       FSERROR);
		} else if (rc == 0) {
			pr_err("%s:qcom,wf-pattern has no data\n", FSERROR);
		} else {
			sprintf(str,
				"%s,effect_id %d,qcom,wf-pattern count =0x%x \n",
				__func__, effect->id, rc);
			fs3001_debug_message(fs3001, str);
		}

		//get qcom,wf-pattern = [3e 3e]
		effect->pattern_length = rc;
		effect->pattern =
			devm_kcalloc(fs3001->dev, effect->pattern_length,
				     sizeof(u8), GFP_KERNEL);
		if (!effect->pattern) {
			rc = -ENOMEM;
			goto err_child;
		}

		rc = of_property_read_u8_array(child_node, "qcom,wf-pattern",
					       effect->pattern,
					       effect->pattern_length);
		if (rc < 0) {
			pr_err("%s:Read qcom,wf-pattern property failed !\n",
			       FSERROR);
			goto err_child;
		} else {
			for (j = 0; j < effect->pattern_length; j++) {
				sprintf(str, "%s,effect->pattern[%d] = =%d \n",
					__func__, j, effect->pattern[j]);
				fs3001_debug_message(fs3001, str);
			}
		}

		//qcom,wf-play-rate-us = <20000>;
		effect->play_rate_us = config->play_rate_us;
		rc = of_property_read_u32(child_node, "qcom,wf-play-rate-us",
					  &tmp);
		if (rc < 0)
			pr_err("%s:Read qcom,wf-play-rate-us failed !\n",
			       FSERROR);
		else {
			if (tmp < 1 || tmp > HAP_PLAY_RATE_US_MAX) {
				rc = -EINVAL;
				goto err_child;
			}
			effect->play_rate_us = tmp;
			sprintf(str, "%s,effect->play_rate_us=%d \n", __func__,
				effect->play_rate_us);
			fs3001_debug_message(fs3001, str);
		}

		//not find it in dts
		rc = of_property_read_u32(child_node, "qcom,wf-repeat-count",
					  &tmp);
		if (rc < 0) {
			pr_err("%s,Read  qcom,wf-repeat-count failed !\n",
			       FSERROR);
		} else {
			for (j = 0; j < ARRAY_SIZE(wf_repeat); j++) {
				if (tmp < 1 || tmp > wf_repeat[ARRAY_SIZE(wf_repeat) - 1]) {
					rc = -EINVAL;
					goto err_child;
				}
				if (tmp <= wf_repeat[j]) {
					break;
				}
			}
			effect->wf_repeat_n = j;
		}

		//"qcom,lra-auto-resonance-disable"
		effect->lra_auto_res_disable = of_property_read_bool(
			child_node, "qcom,lra-auto-resonance-disable");
		sprintf(str, "%s,qcom,lra-auto-resonance-disable = %d\n",
			__func__, effect->lra_auto_res_disable);
		fs3001_debug_message(fs3001, str);

		//qcom,wf-brake-pattern = [02 01 00 00]; get number
		tmp = of_property_count_elems_of_size(
			child_node, "qcom,wf-brake-pattern", sizeof(u8));
		if (tmp <= 0) {
			continue;
		}

		if (tmp > HAP_BRAKE_PATTERN_MAX) {
			pr_err("%s:wf-brake-pattern shouldn't be more than %d bytes\n",
			       FSERROR, HAP_BRAKE_PATTERN_MAX);
			rc = -EINVAL;
			goto err_child;
		} else {
			sprintf(str, "%s,qcom,wf-brake-pattern count=%d \n",
				__func__, tmp);
			fs3001_debug_message(fs3001, str);
		}

		//get qcom,wf-brake-pattern = [02 01 00 00] details
		rc = of_property_read_u8_array(child_node,
					       "qcom,wf-brake-pattern",
					       effect->brake, tmp);
		if (rc < 0) {
			pr_err("%s:Failed to get wf-brake-pattern !\n",
			       FSERROR);
			goto err_child;
		} else {
			for (j = 0; j < tmp; j++) {
				sprintf(str, "%s,effect->brake[%d] = =%d \n",
					__func__, j, effect->brake[j]);
				fs3001_debug_message(fs3001, str);
			}
		}

		effect->brake_pattern_length = tmp;
	}
	return 0;
err_child:
	of_node_put(child_node);
	return rc;
}

//set osc
static int fs3001_haptic_upload_lra(struct fs3001 *fs3001, unsigned int flag)
{
	char str[300];
	sprintf(str, "%s,enter flag=%d\n", __func__, flag);
	fs3001_debug_message(fs3001, str);
	switch (flag) {
	case FS3001_WRITE_ZERO:
		sprintf(str, "%s,write zero to trim_lra!\n", __func__);
		fs3001_debug_message(fs3001, str);
		return fs3001_i2c_write(fs3001, FS3001_FTUNECFG, 0x90);
	case FS3001_F0_CALI:
		sprintf(str, "%s,write f0_cali_data to trim_lra = 0x%02X\n",
			__func__, fs3001->f0_cali_data);
		fs3001_debug_message(fs3001, str);
		if (fs3001->f0_cali_data > U8_MAX)
			return -ERANGE;
		return fs3001_i2c_write(fs3001, FS3001_FTUNECFG, fs3001->f0_cali_data);
	case FS3001_OSC_CALI:
		sprintf(str, "%s,write osc_cali_data to trim_lra = 0x%02X\n",
			__func__, fs3001->osc_cali_data);
		fs3001_debug_message(fs3001, str);
		if (fs3001->osc_cali_data > U8_MAX)
			return -ERANGE;
		return fs3001_i2c_write(fs3001, FS3001_FTUNECFG, fs3001->osc_cali_data);
	default:
		return -EINVAL;
	}
}

static int fs3001_haptic_stop(struct fs3001 *fs3001)
{
	char str[300];
	bool force_flag = true;
	int i_count = 40;
	unsigned char reg_val_00 = 0;
	int ret;

	sprintf(str, "%s, enter, vib_stop_flag = %d\n", __func__,
		fs3001->vib_stop_flag);
	fs3001_debug_message(fs3001, str);

	if (fs3001->vib_stop_flag == true) {
		return 0;
	}

	fs3001->play_mode = FS3001_HAPTIC_STANDBY_MODE;
	ret = fs3001_i2c_write(fs3001, FS3001_OPCTRL, 0);
	if (ret < 0)
		return ret;
	//fs3001_i2c_write_bits_1(fs3001, FS3001_TRGCTRL,1,0,0);//stop trig play

	while (i_count) {
		ret = fs3001_i2c_read(fs3001, FS3001_STATUS, &reg_val_00);
		if (ret < 0)
			return ret;
		if ((reg_val_00 & 0x01) == 0) {
			force_flag = false;
			sprintf(str, "%s, standby state, FS3001_STATUS = %d\n",
				__func__, reg_val_00);
			fs3001_debug_message(fs3001, str);
			break;
		}
		i_count = i_count - 1;
		sprintf(str, "%s, not in standby state, FS3001_STATUS = %d\n",
			__func__, reg_val_00);
		fs3001_debug_message(fs3001, str);
		usleep_range(2000, 2500);
	}
	if (force_flag) {
		pr_info("enter standby mode again\n");
		fs3001_i2c_write(fs3001, FS3001_OPCTRL, 0);
		return -ETIMEDOUT;
	}

	fs3001->vib_stop_flag = true;
	return 0;
}

static int fs3001_haptic_raminit(struct fs3001 *fs3001, bool flag)
{
	pr_info("enter flag = %d\n", flag);

	if (flag) {
		return fs3001_i2c_write_bits_1(fs3001, FS3001_RAMACC, 0x03, 1, 0);
	} else {
		return fs3001_i2c_write_bits_1(fs3001, FS3001_RAMACC, 0x00, 1, 0);
	}
}

static int fs3001_haptic_enable_key(struct fs3001 *fs3001, bool flag)
{
	return fs3001_i2c_write(fs3001, FS3001_ACCKEY, flag ? 0x91 : 0);
}

static int fs3001_haptic_get_vbat(struct fs3001 *fs3001)
{
	char str[300];
	unsigned char reg_val = 0;
	unsigned int vbat_code = 0;
	int result;

	sprintf(str, "%s,enter\n", __func__);
	fs3001_debug_message(fs3001, str);

	result = fs3001_haptic_stop(fs3001);
	if (result)
		return result;
	result = fs3001_i2c_read(fs3001, FS3001_BATS_L, &reg_val);
	if (result < 0)
		return result;
	result = fs3001_i2c_read(fs3001, FS3001_BATS_L, &reg_val);
	if (result < 0)
		return result;
	vbat_code = reg_val;
	result = fs3001_i2c_read(fs3001, FS3001_BATS_H, &reg_val);
	if (result < 0)
		return result;
	vbat_code |= (reg_val & 3) << 8;
	if (!vbat_code)
		return -ERANGE;

	fs3001->vbat = 6000 * vbat_code / 1024;
	if (fs3001->vbat > FS3001_VBAT_MAX) {
		fs3001->vbat = FS3001_VBAT_MAX;
		pr_info("vbat max limit = %dmV\n", fs3001->vbat);
	}
	if (fs3001->vbat < FS3001_VBAT_MIN) {
		fs3001->vbat = FS3001_VBAT_MIN;
		pr_info("vbat min limit = %dmV\n", fs3001->vbat);
	}
	pr_info("fs3001->vbat=%dmV, vbat_code=0x%02X\n", fs3001->vbat,
		vbat_code);
	return 0;
}

static int fs3001_interrupt_clear(struct fs3001 *fs3001)
{
	char str[300];
	unsigned char reg_val = 0;
	int result;

	sprintf(str, "%s, enter\n", __func__);
	fs3001_debug_message(fs3001, str);
	result = fs3001_i2c_read(fs3001, FS3001_INTSTAT1, &reg_val);
	if (result < 0)
		return result;
	sprintf(str, "%s,reg SYSINT=0x%02X\n", __func__, reg_val);
	fs3001_debug_message(fs3001, str);
	result = fs3001_i2c_read(fs3001, FS3001_INTSTAT2, &reg_val);
	sprintf(str, "%s,reg SYSINT=0x%02X\n", __func__, reg_val);
	fs3001_debug_message(fs3001, str);
	return result < 0 ? result : 0;
}

static int fs3001_haptic_set_gain(struct fs3001 *fs3001, unsigned char gain)
{
	unsigned int comp_gain, vbd;
	int result;

	if (gain > 0x80)
		return -ERANGE;
	switch (fs3001->dts_info.fs3001_vbat_mode) {
	case FS3001_HAPTIC_VBAT_COMP_DISABLE:
	case FS3001_HAPTIC_VBAT_COMP_PLAY_AUTO_BRK_DISABLE:
	case FS3001_HAPTIC_VBAT_COMP_PLAY_AUTO_BRK_ENABLE:
		return fs3001_i2c_write(fs3001, FS3001_GAINCFG, gain);
	case FS3001_HAPTIC_VBAT_COMP_PLAY_GAIN_BRK_DISABLE:
		result = fs3001_haptic_get_vbat(fs3001);
		if (result)
			return result;
		comp_gain = gain * FS3001_VBAT_REFER / fs3001->vbat;
		comp_gain = min_t(unsigned int, comp_gain,
				  128 * FS3001_VBAT_REFER / FS3001_VBAT_MIN);
		return fs3001_i2c_write(fs3001, FS3001_GAINCFG, comp_gain);
	case FS3001_HAPTIC_VBAT_COMP_PLAY_REG_BRK_DISABLE:
	case FS3001_HAPTIC_VBAT_COMP_PLAY_REG_BRK_ENABLE:
		result = fs3001_haptic_get_vbat(fs3001);
		if (result)
			return result;
		/* Voltage is stored in mV, while the six-bit code spans six volts. */
		vbd = min_t(unsigned int, 63, 64 * fs3001->vbat / 6000);
		result = fs3001_i2c_write_bits_1(fs3001, FS3001_VCOMPCFG, vbd, 5, 0);
		return result ? result : fs3001_i2c_write(fs3001, FS3001_GAINCFG, gain);
	default:
		return -EINVAL;
	}
}

//vbat mode
static int fs3001_haptic_vbat_mode_config(struct fs3001 *fs3001,
					  unsigned int mode)
{
	char str[300];
	sprintf(str, "%s, enter mode = %d\n", __func__, mode);
	fs3001_debug_message(fs3001, str);

	switch (mode) {
	case FS3001_HAPTIC_VBAT_COMP_DISABLE:
	case FS3001_HAPTIC_VBAT_COMP_PLAY_GAIN_BRK_DISABLE:
		return fs3001_i2c_write_bits_1(fs3001, FS3001_VCOMPCTRL, 0x00, 4, 0);
	case FS3001_HAPTIC_VBAT_COMP_PLAY_REG_BRK_DISABLE:
		return fs3001_i2c_write_bits_1(fs3001, FS3001_VCOMPCTRL, 0x12, 4, 0);
	case FS3001_HAPTIC_VBAT_COMP_PLAY_AUTO_BRK_DISABLE:
		return fs3001_i2c_write_bits_1(fs3001, FS3001_VCOMPCTRL, 0x02, 4, 0);
	case FS3001_HAPTIC_VBAT_COMP_PLAY_REG_BRK_ENABLE:
		return fs3001_i2c_write_bits_1(fs3001, FS3001_VCOMPCTRL, 0x13, 4, 0);
	case FS3001_HAPTIC_VBAT_COMP_PLAY_AUTO_BRK_ENABLE:
		return fs3001_i2c_write_bits_1(fs3001, FS3001_VCOMPCTRL, 0x03, 4, 0);
	default:
		return -EINVAL;
	}
}

//vbat compensate
static int fs3001_haptic_ram_vbat_compensate(struct fs3001 *fs3001, bool flag)
{
	char str[300];
	sprintf(str, "%s, enter flag = %d\n", __func__, flag);
	fs3001_debug_message(fs3001, str);

	return fs3001_haptic_vbat_mode_config(fs3001, flag ?
		fs3001->dts_info.fs3001_vbat_mode : FS3001_HAPTIC_VBAT_COMP_DISABLE);
}

static int fs3001_haptic_play_mode(struct fs3001 *fs3001,
				   unsigned char play_mode)
{
	u8 mode = 0, detect = 0, tune_disable = 1;
	int result;

	switch (play_mode) {
	case FS3001_HAPTIC_STANDBY_MODE:
		result = fs3001_haptic_stop(fs3001);
		if (result)
			return result;
		break;
	case FS3001_HAPTIC_RAM_MODE:
	case FS3001_HAPTIC_RAM_LOOP_MODE:
	case FS3001_HAPTIC_TRIG_MODE:
		break;
	case FS3001_HAPTIC_RTP_MODE:
		mode = 1;
		break;
	case FS3001_HAPTIC_CONT_MODE:
		mode = 2;
		break;
	case FS3001_HAPTIC_F0_DETECT_MODE:
		mode = 2;
		detect = 1;
		break;
	case FS3001_HAPTIC_F0_CALI_MODE:
		mode = 3;
		detect = 1;
		tune_disable = 0;
		break;
	default:
		return -EINVAL;
	}
	result = fs3001_i2c_write_bits_1(fs3001, FS3001_SYSCTRL, mode, 1, 0);
	if (!result)
		result = fs3001_i2c_write_bits_1(fs3001, FS3001_FDETCTRL, detect, 7, 7);
	if (!result)
		result = fs3001_i2c_write_bits_1(fs3001, FS3001_FDETCTRL, tune_disable, 4, 4);
	if (!result)
		fs3001->play_mode = play_mode;
	return result;
}

static int fs3001_haptic_play_go(struct fs3001 *fs3001)
{
	unsigned char reg_val = 0;
	int result, cleanup;

	result = fs3001_i2c_write(fs3001, FS3001_OPCTRL, 0);
	if (result < 0)
		return result;
	result = fs3001_haptic_enable_key(fs3001, true);
	if (!result)
		result = fs3001_i2c_write_bits_1(fs3001, FS3001_ANACTRL, 1, 6, 6);
	if (!result) {
		/* A failed bus write may still have reached the chip. Do not let a
		 * cached standby flag suppress the required recovery stop.
		 */
		fs3001->vib_stop_flag = false;
		result = fs3001_i2c_write(fs3001, FS3001_OPCTRL, 1);
	}
	if (!result) {
		result = fs3001_i2c_read(fs3001, FS3001_STATUS, &reg_val);
		if (result >= 0)
			result = 0;
	}
	cleanup = fs3001_i2c_write_bits_1(fs3001, FS3001_ANACTRL, 0, 6, 6);
	if (!result)
		result = cleanup;
	cleanup = fs3001_haptic_enable_key(fs3001, false);
	if (!result)
		result = cleanup;
	if (result)
		fs3001_haptic_stop(fs3001);
	return result;
}

static int fs3001_haptic_set_wav_seq(struct fs3001 *fs3001, unsigned char wav,
				     unsigned char seq)
{
	char str[300];
	sprintf(str, "%s, enter wav=%d  seq=%d\n", __func__, wav, seq);
	fs3001_debug_message(fs3001, str);

	if (wav >= FS3001_SEQUENCER_SIZE || seq > 127)
		return -EINVAL;
	return fs3001_i2c_write_bits_1(fs3001, FS3001_WFSCFG1 + wav, seq, 6, 0);
}

static int fs3001_haptic_set_wav_loop(struct fs3001 *fs3001, unsigned char wav,
				      unsigned char loop)
{
	char str[300];
	sprintf(str, "%s, enter  wav=%d   loop=%d\n", __func__, wav, loop);
	fs3001_debug_message(fs3001, str);

	if (wav >= FS3001_SEQUENCER_SIZE || loop > 15)
		return -EINVAL;
	return fs3001_i2c_write_bits_1(fs3001, FS3001_WFSLOOP1 + wav / 2,
				      loop, wav % 2 ? 7 : 3, wav % 2 ? 4 : 0);
}

//haptic f0 cali
static int fs3001_haptic_read_lra_f0(struct fs3001 *fs3001)
{
	int ret = 0;
	unsigned char reg_val = 0;
	unsigned int f0_reg = 0;
	unsigned long f0_tmp = 0;

	pr_info("enter\n");
	//F_LRA_F0_L
	ret = fs3001_i2c_read(fs3001, FS3001_F0CALB_L, &reg_val);
	if (ret < 0)
		return ret;
	ret = fs3001_i2c_read(fs3001, FS3001_F0CALB_L, &reg_val);
	if (ret < 0)
		return ret;
	f0_reg = reg_val;
	//F_LRA_F0_H
	ret = fs3001_i2c_read(fs3001, FS3001_F0CALB_H, &reg_val);
	if (ret < 0)
		return ret;
	f0_reg = f0_reg | (reg_val << 8);
	if (!f0_reg) {
		pr_err("%s:didn't get lra f0 because f0_reg value is 0!\n",
		       FSERROR);
		fs3001->f0 = 0;
		return -ERANGE;
	} else {
		f0_tmp = FS3001_BASE_FRE * 10 / f0_reg;
		fs3001->f0 = (unsigned int)f0_tmp;
		pr_info("lra_f0=%d\n", fs3001->f0);
	}

	return 0;
}

static int fs3001_haptic_read_cont_f0(struct fs3001 *fs3001)
{
	int ret = 0;
	unsigned char reg_val = 0;
	unsigned int f0_reg = 0;
	unsigned long f0_tmp = 0;

	pr_info("enter\n");
	ret = fs3001_i2c_read(fs3001, FS3001_F0TRK_L, &reg_val);
	if (ret < 0)
		return ret;
	ret = fs3001_i2c_read(fs3001, FS3001_F0TRK_L, &reg_val);
	if (ret < 0)
		return ret;
	f0_reg = reg_val;
	ret = fs3001_i2c_read(fs3001, FS3001_F0TRK_H, &reg_val);
	if (ret < 0)
		return ret;
	f0_reg = f0_reg | (reg_val << 8);

	if (!f0_reg) {
		pr_err("%s:didn't get cont f0 because f0_reg value is 0!\n",
		       FSERROR);
		return -ERANGE;
	} else {
		f0_tmp = FS3001_BASE_FRE * 10 / f0_reg;
		fs3001->cont_f0 = (unsigned int)f0_tmp;
		pr_info("cont_f0=%d\n", fs3001->cont_f0);
	}
	return 0;
}

//get f0, no cali operation
static int fs3001_haptic_cont_get_f0(struct fs3001 *fs3001)
{
	u8 mode = fs3001->play_mode, status;
	unsigned int tries;
	int result, cleanup;

	if (mode != FS3001_HAPTIC_F0_DETECT_MODE && mode != FS3001_HAPTIC_F0_CALI_MODE)
		return -EINVAL;
	result = fs3001_haptic_stop(fs3001);
	if (!result)
		result = fs3001_haptic_play_mode(fs3001, mode);
	if (!result)
		result = fs3001_haptic_play_go(fs3001);
	if (result)
		goto stop;
	for (tries = 0; tries < 200; tries++) {
		if (READ_ONCE(fs3001->stopping) || !READ_ONCE(fs3001->hapstream_stop_flag)) {
			result = -ECANCELED;
			goto stop;
		}
		usleep_range(10000, 10500);
		result = fs3001_i2c_read(fs3001, FS3001_DIGSTAT, &status);
		if (result < 0)
			goto stop;
		if ((status >> 4) == FS3001_DIGSTAT_B7_4_OPS_OFF)
			break;
	}
	result = tries == 200 ? -ETIMEDOUT : fs3001_haptic_read_lra_f0(fs3001);
	if (!result)
		result = fs3001_haptic_read_cont_f0(fs3001);
stop:
	cleanup = fs3001_haptic_stop(fs3001);
	return result ? result : cleanup;
}

static int fs3001_haptic_set_repeat_wav_seq(struct fs3001 *fs3001,
					    unsigned char seq)
{
	u8 waveform, loop;
	int result;

	if (seq > 127)
		return -EINVAL;
	result = fs3001_i2c_read(fs3001, FS3001_WFSCFG1, &waveform);
	if (!result)
		result = fs3001_i2c_read(fs3001, FS3001_WFSLOOP1, &loop);
	if (!result)
		result = fs3001_write_pair(fs3001, FS3001_WFSCFG1, (waveform & 0x80) | seq,
					   FS3001_WFSLOOP1, (loop & 0xf0) | 15);
	if (!result) {
		fs3001->seq[0] = seq;
		fs3001->loop[0] = 15;
	}
	return result;
}

static int fs3001_haptic_set_pgagain(struct fs3001 *fs3001,
				     unsigned char pgagain)
{
	pr_info("enter pgagain=0x%2x\n", pgagain);
	if (pgagain > 15)
		return -EINVAL;
	return fs3001_i2c_write_bits_1(fs3001, FS3001_PGACTRL, pgagain, 3, 0);
}

static int fs3001_haptic_set_pwm(struct fs3001 *fs3001, unsigned char mode)
{
	char str[300];
	sprintf(str, "%s, enter mode=%d\n", __func__, mode);
	fs3001_debug_message(fs3001, str);

	if (mode > 3)
		return -EINVAL;
	return fs3001_i2c_write_bits_1(fs3001, FS3001_SYSCTRL, mode, 5, 4);
}

static int16_t fs3001_haptic_effect_strength(struct fs3001 *fs3001)
{
	char str[300];
	sprintf(str, "%s, enter fs3001->play.vmax_mv =0x%x\n", __func__,
		fs3001->play.vmax_mv);
	fs3001_debug_message(fs3001, str);
#if 0
	switch (fs3001->play.vmax_mv)
	{
		case FS3001_LIGHT_MAGNITUDE:
			fs3001->level = 0x30;
			break;
		case FS3001_MEDIUM_MAGNITUDE:
			fs3001->level = 0x50;
			break;
		case FS3001_STRONG_MAGNITUDE:
			fs3001->level = 0x80;
			break;
		default:
			break;
	}
#else
	if (fs3001->play.vmax_mv >= 0x7FFF)
		fs3001->level = 0x80; //128
	else if (fs3001->play.vmax_mv <= 0x3FFF)
		fs3001->level = 0x1E; //30
	else
		fs3001->level = (fs3001->play.vmax_mv - 16383) / 128;
	if (fs3001->level < 0x1E)
		fs3001->level = 0x1E; //30
#endif

	sprintf(str, "%s,fs3001->level =0x%x\n", __func__, fs3001->level);
	fs3001_debug_message(fs3001, str);

	return 0;
}

#include "fs3001_rtp.h"

/* The common playback worker owns lock on entry and return. Its immutable
 * firmware reference remains local while atomic commands invalidate generation.
 */
static int fs3001_play_rtp_locked(struct fs3001 *fs, u32 generation)
{
	const struct firmware *firmware = NULL;
	unsigned int index = fs->rtp_file_num;
	int result;

	if (index >= ARRAY_SIZE(fs3001_rtp_name)) {
		result = -EINVAL;
		goto out;
	}
	/* No lock across a firmware lookup; stop/removal can invalidate generation.
	 * The held device reference and drained work own the request's lifetime.
	 */
	mutex_unlock(&fs->lock);
	result = request_firmware(&firmware, fs3001_rtp_name[index], fs->dev);
	mutex_lock(&fs->lock);
	if (result)
		goto out;
	if (fs3001_rtp_cancelled(fs, generation)) {
		result = -ECANCELED;
		goto out;
	}
	result = fs3001_haptic_upload_lra(fs, FS3001_OSC_CALI);
	if (!result)
		result = fs3001_rtp_transfer(fs, firmware->data, firmware->size, generation);
out:
	WRITE_ONCE(fs->rtp_update_flag, result);
	release_firmware(firmware);
	return result;
}

//play a 10s rtp file, then get fs3001->microsecond
static int fs3001_rtp_osc_calibration(struct fs3001 *fs3001)
{
	const struct firmware *rtp_file;
	int result;

	/* Caller owns lock and the interface gate throughout this measurement. */
	result = request_firmware(&rtp_file, fs3001_rtp_name[0], fs3001->dev);
	if (result)
		return result;
	result = fs3001_rtp_transfer(fs3001, rtp_file->data, rtp_file->size,
				      READ_ONCE(fs3001->playback_generation));
	if (!result)
		fs3001->rtp_len = rtp_file->size;
	release_firmware(rtp_file);
	return result;
}

static unsigned int get_d2sgain(unsigned char uc_0x2A)
{
	switch (uc_0x2A) {
	case 0:
		return 25;
	case 1:
		return 50;
	case 2:
		return 100;
	case 3:
		return 200;
	case 4:
		return 400;
	case 5:
	case 6:
	case 7:
		return 800;
	case 8:
		return 125;
	case 9:
		return 250;
	case 10:
		return 500;
	case 11:
		return 1000;
	case 12:
		return 2000;
	case 13:
	case 14:
	case 15:
		return 4000;
	default:
		return 800;
	}
}

static int fs3001_haptic_get_lra_resistance(struct fs3001 *fs3001)
{
	struct fs3001_diagnostic_state saved = { 0 };
	unsigned int sample, total = 0, resistance = 0, i;
	u8 gain;
	int result, cleanup;

	/* The caller serializes the whole gain/calibration/measurement transaction. */
	result = fs3001_haptic_stop(fs3001);
	if (!result)
		result = fs3001_haptic_diagnostic_sequence(fs3001, &saved);
	if (!result)
		result = fs3001_i2c_write(fs3001, FS3001_SWDIAG1, 0xfa);
	if (result)
		goto restore;
	usleep_range(1000, 2000);
	for (i = 0; i < FS3001_OFFSET_RETRIES; i++) {
		result = fs3001_haptic_sar_sample(fs3001, 0x90, &sample);
		if (result)
			goto restore;
		total += sample;
	}
	result = fs3001_i2c_read(fs3001, FS3001_PGACTRL, &gain);
	if (!result)
		result = fs3001_lra_resistance(fs3001->offset, total / FS3001_OFFSET_RETRIES,
					      get_d2sgain(gain & 15), &resistance);
restore:
	cleanup = fs3001_haptic_diagnostic_restore(fs3001, &saved);
	if (!result)
		result = cleanup;
	if (!result)
		fs3001->lra = resistance;
	return result;
}

static int fs3001_container_update(struct fs3001 *fs3001,
				   struct fs3001_container *fs3001_cont)
{
	const struct i2c_adapter_quirks *quirks = fs3001->i2c->adapter->quirks;
	struct fs3001_fw_layout image;
	unsigned int ae, af;
	size_t offset, count, limit = 128;
	int ret, cleanup;

	if (!fs3001_cont || fs3001_cont->len < 0)
		return -EINVAL;
	ret = fs3001_validate_firmware(fs3001_cont->data, fs3001_cont->len, &image);
	if (ret)
		return ret; /* Invalid input must cause no register access at all. */
	if (quirks && quirks->max_write_len) {
		if (quirks->max_write_len < 2)
			return -EMSGSIZE;
		limit = min_t(size_t, limit, quirks->max_write_len - 1);
	}
	ae = image.base >> 1;
	af = image.base - (image.base >> 2);
	mutex_lock(&fs3001->lock);
	if (fs3001->stopping) {
		mutex_unlock(&fs3001->lock);
		return -ENODEV;
	}
	if (!READ_ONCE(fs3001->hapstream_stop_flag)) {
		mutex_unlock(&fs3001->lock);
		return -EBUSY;
	}
	fs3001->ram_init = 0;
	fs3001->ram.len = 0;
	ret = fs3001_haptic_stop(fs3001);
	if (ret)
		goto out;
	ret = fs3001_haptic_raminit(fs3001, true);
	if (ret)
		goto disable;

#define RAM_STEP(operation) do { ret = (operation); if (ret < 0) goto disable; } while (0)
	RAM_STEP(fs3001_i2c_write_bits_1(fs3001, FS3001_WFSBASE_H, image.base >> 8, 3, 0));
	RAM_STEP(fs3001_i2c_write(fs3001, FS3001_WFSBASE_L, image.base & 0xff));
	RAM_STEP(fs3001_i2c_write_bits_1(fs3001, FS3001_RTPFIFOAE_H, ae >> 8, 3, 0));
	RAM_STEP(fs3001_i2c_write(fs3001, FS3001_RTPFIFOAE_L, ae & 0xff));
	RAM_STEP(fs3001_i2c_write_bits_1(fs3001, FS3001_RTPFIFOAF_H, af >> 8, 3, 0));
	RAM_STEP(fs3001_i2c_write(fs3001, FS3001_RTPFIFOAF_L, af & 0xff));
	RAM_STEP(fs3001_i2c_write_bits_1(fs3001, FS3001_RAMADDR_H, image.base >> 8, 3, 0));
	RAM_STEP(fs3001_i2c_write(fs3001, FS3001_RAMADDR_L, image.base & 0xff));
	for (offset = 0; offset < image.payload; offset += count) {
		count = min_t(size_t, limit, image.payload - offset);
		RAM_STEP(fs3001_i2c_writes(fs3001, FS3001_RAMWDATA,
					 fs3001_cont->data + FS3001_RAM_HEADER + offset, count));
	}
	/* Verify every byte through the real read path before advertising success. */
	RAM_STEP(fs3001_i2c_write_bits_1(fs3001, FS3001_RAMADDR_H, image.base >> 8, 3, 0));
	RAM_STEP(fs3001_i2c_write(fs3001, FS3001_RAMADDR_L, image.base & 0xff));
	for (offset = 0; offset < image.payload; offset++) {
		u8 value;

		RAM_STEP(fs3001_i2c_read(fs3001, FS3001_RAMRDATA, &value));
		if (value != fs3001_cont->data[FS3001_RAM_HEADER + offset]) {
			ret = -EIO;
			goto disable;
		}
	}
#undef RAM_STEP
	ret = 0;
disable:
	cleanup = fs3001_haptic_raminit(fs3001, false);
	if (!ret && cleanup)
		ret = cleanup;
	if (!ret) {
		fs3001->ram.baseaddr_shift = 2;
		fs3001->ram.ram_shift = FS3001_RAM_HEADER;
		fs3001->ram.base_addr = image.base;
		fs3001->ram.check_sum = image.checksum;
		fs3001->ram.len = fs3001_cont->len;
		fs3001->ram_init = 1;
	}
out:
	fs3001->ram_update_flag = ret;
	mutex_unlock(&fs3001->lock);
	return ret;
}

static void fs3001_ram_loaded(const struct firmware *cont, void *context)
{
	struct fs3001 *fs3001 = context;
	struct fs3001_container *fs3001_fw;
	struct fs3001_fw_layout image;
	int ret = 0;
	pr_info("enter\n");
	if (!cont) {
		pr_err("%s:failed to read %s\n", FSERROR, fs3001_ram_name);
		return;
	}
	pr_info("loaded %s - size: %zu bytes\n", fs3001_ram_name,
		cont ? cont->size : 0);

	//for debug	xxxx, print bin file content
	//	for(i=0; i < cont->size; i++) {
	//		pr_info("addr: 0x%04x, data: 0x%02X\n",i, *(cont->data+i));
	//	}

	ret = fs3001_validate_firmware(cont->data, cont->size, &image);
	if (ret) {
		pr_err("%s:invalid RAM firmware: %d\n", FSERROR, ret);
		release_firmware(cont);
		return;
	}

	//fs3001 ram update less then 128kB
	fs3001_fw = kzalloc(struct_size(fs3001_fw, data, cont->size), GFP_KERNEL);
	if (!fs3001_fw) {
		release_firmware(cont);
		pr_err("%s:error allocating memory\n", FSERROR);
		return;
	}
	fs3001_fw->len = cont->size;
	memcpy(fs3001_fw->data, cont->data, cont->size);
	release_firmware(cont);
	ret = fs3001_container_update(fs3001, fs3001_fw);
	if (ret) {
		kfree(fs3001_fw);
		pr_err("%s:ram firmware update failed!\n", FSERROR);
	} else {
		kfree(fs3001_fw);
		pr_info("ram firmware update complete!\n");
	}
}

static int fs3001_ram_update(struct fs3001 *fs3001)
{
	const struct firmware *firmware;
	int ret;

	pr_info("enter\n");
	if (!READ_ONCE(fs3001->ram_work_ready))
		return -EAGAIN;
	mutex_lock(&fs3001->lock);
	if (fs3001->stopping) {
		mutex_unlock(&fs3001->lock);
		return -ENODEV;
	}
	if (!fs3001->hardware_ready) {
		mutex_unlock(&fs3001->lock);
		return -EAGAIN;
	}
	fs3001->ram_init = 0;
	fs3001->rtp_init = 0;
	fs3001->ram.len = 0;
	mutex_unlock(&fs3001->lock);

	/* Work/sysfs already run in sleepable context. A synchronous request lets
	 * cancel_delayed_work_sync drain firmware processing, not just its launch.
	 */
	ret = request_firmware(&firmware, fs3001_ram_name, fs3001->dev);
	if (ret) {
#ifdef FS_READ_BIN_FLEXBALLY
		mutex_lock(&fs3001->lock);
		if (!fs3001->stopping && fs3001->ram_load_attempts < 20) {
			fs3001->ram_load_attempts++;
			schedule_delayed_work(&fs3001->ram_work, msecs_to_jiffies(1000));
		}
		mutex_unlock(&fs3001->lock);
#endif
		return ret;
	}
	fs3001_ram_loaded(firmware, fs3001);
	ret = READ_ONCE(fs3001->ram_update_flag);
	return fs3001->ram_init ? 0 : ret < 0 ? ret : -EIO;
}

//compare fs3001->microsecond and theory_time, get fs3001->osc_cali_data and set this value to osc
static int fs3001_rtp_trim_lra_calibration(struct fs3001 *fs3001)
{
	u8 control;
	u64 theory;
	unsigned int code, rate;
	int result = fs3001_i2c_read(fs3001, FS3001_SYSCTRL, &control);

	if (result < 0)
		return result;
	rate = (control >> 4) & 3;
	rate = rate == 0 ? 12000 : rate == 1 ? 24000 : 48000;
	result = fs3001_rtp_theory_us(fs3001->rtp_len, rate, &theory);
	if (!result)
		result = fs3001_osc_trim_code(theory, fs3001->microsecond, &code);
	if (!result)
		result = fs3001_i2c_write(fs3001, FS3001_FTUNECFG, code);
	if (!result)
		fs3001->osc_cali_data = code;
	return result;
}

static enum hrtimer_restart fs3001_vibrator_timer_func(struct hrtimer *timer)
{
	struct fs3001 *fs3001 = container_of(timer, struct fs3001, timer);
	unsigned long flags;

	spin_lock_irqsave(&fs3001->producer_lock, flags);
	if (!READ_ONCE(fs3001->stopping) && READ_ONCE(fs3001->hapstream_stop_flag) &&
	    fs3001->timer_generation == fs3001->playback_generation) {
		fs3001->state = 0;
		fs3001->ff_active_id = -1;
		queue_work(fs3001->work_queue, &fs3001->long_vibrate_work);
	}
	spin_unlock_irqrestore(&fs3001->producer_lock, flags);
	wake_up_all(&fs3001->stop_wait_q);

	return HRTIMER_NORESTART;
}

static int fs3001_haptic_trig_config(struct fs3001 *fs3001)
{
	pr_info("enter\n");

	if (fs3001->isUsedIntn == false) {
		fs3001_i2c_write_bits_1(fs3001, FS3001_INTCTRL, 0, 7, 7);
	}

	return 0;
}

//motor protect
static int fs3001_haptic_swicth_motor_protect_config(struct fs3001 *fs3001,
						     bool flag)
{
	pr_info("enter\n");
	fs3001_i2c_write_bits_1(fs3001, FS3001_DCCTRL, flag ? 1 : 0, 7, 7);
	return 0;
}

static int fs3001_haptic_set_f0_ref(struct fs3001 *fs3001)
{
	unsigned int reference = fs3001->dts_info.fs3001_f0_ref, period;
	int result;

	if (!reference)
		return -EINVAL;
	period = FS3001_BASE_FRE * 10 / reference;
	if (!period || period > U16_MAX)
		return -ERANGE;
	result = fs3001_i2c_write(fs3001, FS3001_F0SET_L, period & 255);
	return result ? result : fs3001_i2c_write(fs3001, FS3001_F0SET_H, period >> 8);
}

static int fs3001_haptic_f0_calibration(struct fs3001 *fs3001)
{
	u8 saved, value = 0;
	unsigned int code, mode = fs3001->dts_info.fs3001_f0_cali_mode;
	int result, cleanup;

	if (mode > FS3001_F0_CALI_MODE_FORMULA)
		return -EINVAL;
	result = fs3001_i2c_read(fs3001, FS3001_FTUNECFG, &saved);
	if (result < 0)
		return result;
	result = fs3001_haptic_set_f0_ref(fs3001);
	if (!result)
		result = fs3001_haptic_upload_lra(fs3001, FS3001_WRITE_ZERO);
	if (!result)
		result = fs3001_haptic_play_mode(fs3001, mode == FS3001_F0_CALI_MODE_AUTO ?
			FS3001_HAPTIC_F0_CALI_MODE : FS3001_HAPTIC_F0_DETECT_MODE);
	if (!result)
		result = fs3001_haptic_cont_get_f0(fs3001);
	if (!result && mode == FS3001_F0_CALI_MODE_AUTO) {
		result = fs3001_i2c_read(fs3001, FS3001_FTUNEDS, &value);
		code = value;
		if (result >= 0)
			result = 0;
	} else if (!result) {
		result = fs3001_f0_trim_code(fs3001->f0, fs3001->dts_info.fs3001_f0_ref, &code);
	}
	if (!result && (!code || code == U8_MAX))
		result = -ERANGE;
	if (!result)
		result = fs3001_i2c_write(fs3001, FS3001_FTUNECFG, code);
	cleanup = fs3001_haptic_stop(fs3001);
	if (!result)
		result = cleanup;
	if (result)
		fs3001_i2c_write(fs3001, FS3001_FTUNECFG, saved);
	else
		fs3001->f0_cali_data = code;
	return result;
}

//haptic cont
static int fs3001_haptic_cont_config(struct fs3001 *fs3001)
{
	int result = fs3001_haptic_play_mode(fs3001, FS3001_HAPTIC_CONT_MODE);

	return result ? result : fs3001_haptic_play_go(fs3001);
}

static int fs3001_haptic_play_wav_seq(struct fs3001 *fs3001, unsigned char flag)
{
	int result;

	if (!flag)
		return fs3001_haptic_stop(fs3001);
	result = fs3001_haptic_play_mode(fs3001, FS3001_HAPTIC_RAM_MODE);
	return result ? result : fs3001_haptic_play_go(fs3001);
}

#ifdef TIMED_OUTPUT
static int fs3001_vibrator_get_time(struct timed_output_dev *dev)
{
	struct fs3001 *fs3001 = container_of(dev, struct fs3001, vib_dev);
	pr_info("enter\n");
	if (hrtimer_active(&fs3001->timer)) {
		ktime_t r = hrtimer_get_remaining(&fs3001->timer);
		return ktime_to_ms(r);
	}
	return 0;
}

static void fs3001_vibrator_enable(struct timed_output_dev *dev, int value)
{
	struct fs3001 *fs3001 = container_of(dev, struct fs3001, vib_dev);

	pr_info("enter\n");
	mutex_lock(&fs3001->lock);
	fs3001_haptic_stop(fs3001);
	if (value > 0) {
		fs3001_haptic_ram_vbat_compensate(fs3001, false);
		fs3001_haptic_play_wav_seq(fs3001, value);
	}
	mutex_unlock(&fs3001->lock);
	pr_info("exit\n");
}
#else
static enum led_brightness
fs3001_haptic_brightness_get(struct led_classdev *cdev)
{
	struct fs3001 *fs3001 = container_of(cdev, struct fs3001, vib_dev);
	pr_info("enter\n");
	return fs3001->amplitude;
}

static int fs3001_haptic_brightness_apply(struct led_classdev *cdev,
					 enum led_brightness level)
{
	struct fs3001 *fs = container_of(cdev, struct fs3001, vib_dev);
	unsigned long flags;
	int result = 0;

	/* LED, FF and activation now share one generation-safe hardware worker.
	 * Keep LED's existing configured RAM sequence, rather than remapping it as
	 * an FF effect. Accepted commands report asynchronous errors via state.
	 */
	spin_lock_irqsave(&fs->producer_lock, flags);
	if (READ_ONCE(fs->stopping))
		result = -ENODEV;
	else if (!READ_ONCE(fs->hapstream_stop_flag) || READ_ONCE(fs->audio_active) ||
		 READ_ONCE(fs->audio_stopping) || READ_ONCE(fs->osc_cali_run) || fs->control_active)
		result = -EBUSY;
	else if (level && (!READ_ONCE(fs->hardware_ready) || !READ_ONCE(fs->ram_init) ||
		 READ_ONCE(fs->ram_update_flag) < 0))
		result = READ_ONCE(fs->ram_update_flag) < 0 ? READ_ONCE(fs->ram_update_flag) : -EAGAIN;
	else {
		fs->amplitude = level;
		fs->led_request = true;
		fs->ff_pending = false;
		fs->ff_active_id = -1;
		fs->state = !!level;
		fs->playback_generation++;
		fs->rtp_irq_error = 0;
		atomic_set(&fs->exit_in_rtp_loop, !level);
		wake_up_all(&fs->wait_q);
		queue_work(fs->work_queue, &fs->long_vibrate_work);
	}
	spin_unlock_irqrestore(&fs->producer_lock, flags);
	return result;
}

static int fs3001_haptic_brightness_set(struct led_classdev *cdev,
				       enum led_brightness level)
{
	struct fs3001 *fs = container_of(cdev, struct fs3001, vib_dev);
	int result;

	down_read(&fs->interface_lock);
	result = READ_ONCE(fs->stopping) ? -ENODEV :
		 !smp_load_acquire(&fs->hapstream_stop_flag) ? -EBUSY :
		 fs3001_haptic_brightness_apply(cdev, level);
	up_read(&fs->interface_lock);
	return result;
}
#endif

static int
fs3001_haptic_audio_ctr_list_insert(struct haptic_audio *haptic_audio,
				    struct haptic_ctr *haptic_ctr,
				    struct device *dev)
{
	struct haptic_ctr *p_new = NULL;
	struct haptic_ctr *entry;
	unsigned int pending = 0;
	pr_info("enter\n");

	if (!haptic_ctr)
		return -EINVAL;
	list_for_each_entry(entry, &haptic_audio->ctr_list, list)
		if (++pending >= FS3001_AUDIO_MAX_PENDING)
			return -ENOSPC;
	p_new = kzalloc(sizeof(*p_new), GFP_KERNEL);
	if (p_new == NULL) {
		pr_err("%s:kzalloc memory fail\n", FSERROR);
		return -ENOMEM;
	}
	//update new list info
	p_new->cnt = haptic_ctr->cnt;
	p_new->cmd = haptic_ctr->cmd;
	p_new->play = haptic_ctr->play;
	p_new->wavseq = haptic_ctr->wavseq;
	p_new->loop = haptic_ctr->loop;
	p_new->gain = haptic_ctr->gain;

	INIT_LIST_HEAD(&(p_new->list));
	list_add(&(p_new->list), &(haptic_audio->ctr_list));
	return 0;
}

static int fs3001_haptic_audio_ctr_list_clear(struct haptic_audio *haptic_audio)
{
	struct haptic_ctr *p_ctr = NULL;
	struct haptic_ctr *p_ctr_bak = NULL;
	pr_info("enter\n");

	list_for_each_entry_safe_reverse (p_ctr, p_ctr_bak,
					  &(haptic_audio->ctr_list), list) {
		list_del(&p_ctr->list);
		kfree(p_ctr);
	}

	return 0;
}

static int fs3001_haptic_audio_off(struct fs3001 *fs3001)
{
	unsigned long flags;
	int result = fs3001_haptic_set_gain(fs3001, 0x80);
	int cleanup = fs3001_haptic_stop(fs3001);

	if (cleanup)
		fs3001->ram_init = 0;
	if (!result)
		result = cleanup;
	fs3001->gun_type = 0xff;
	fs3001->bullet_nr = 0;
	if (fs3001->wk_lock_flag) {
		pm_relax(fs3001->dev);
		fs3001->wk_lock_flag = 0;
	}
	spin_lock_irqsave(&fs3001->producer_lock, flags);
	fs3001->audio_active = false;
	spin_unlock_irqrestore(&fs3001->producer_lock, flags);
	return result;
}

static int fs3001_haptic_audio_init(struct fs3001 *fs3001)
{
	pr_info("enter\n");
	return fs3001_haptic_set_wav_seq(fs3001, 0x01, 0x00);
}

static int fs3001_haptic_activate(struct fs3001 *fs3001)
{
	char str[300];
	sprintf(str, "%s, enter\n", __func__);
	fs3001_debug_message(fs3001, str);

	{
		int result = fs3001_interrupt_clear(fs3001);

		return result ? result : fs3001_i2c_write_bits_1(fs3001, FS3001_INTMASK1, 0, 6, 6);
	}
}

static int fs3001_haptic_start(struct fs3001 *fs3001)
{
	char str[300];
	sprintf(str, "%s, enter\n", __func__);
	fs3001_debug_message(fs3001, str);

	{
		int result = fs3001_haptic_activate(fs3001);

		return result ? result : fs3001_haptic_play_go(fs3001);
	}
}

static void fs3001_haptic_audio_work_routine(struct work_struct *work)
{
	struct fs3001 *fs3001 =
		container_of(work, struct fs3001, haptic_audio.work);
	struct haptic_audio *haptic_audio = NULL;
	struct haptic_ctr *p_ctr = NULL;
	struct haptic_ctr *p_ctr_bak = NULL;
	unsigned int ctr_list_flag = 0;
	unsigned int ctr_list_input_cnt = 0;
	unsigned int ctr_list_output_cnt = 0;
	unsigned int ctr_list_diff_cnt = 0;
	unsigned int ctr_list_del_cnt = 0;
	struct haptic_ctr command;
	int result = 0;

	pr_info("enter\n");

	haptic_audio = &(fs3001->haptic_audio);
	mutex_lock(&fs3001->audio_control);
	if (READ_ONCE(fs3001->stopping) || !READ_ONCE(fs3001->hapstream_stop_flag) ||
	    !READ_ONCE(fs3001->audio_active) || READ_ONCE(fs3001->audio_stopping))
		goto unlock_control;
	mutex_lock(&fs3001->haptic_audio.lock);
	memset(&fs3001->haptic_audio.ctr, 0, sizeof(struct haptic_ctr));
	ctr_list_flag = 0;
	list_for_each_entry_safe_reverse (p_ctr, p_ctr_bak,
					  &(haptic_audio->ctr_list), list) {
		ctr_list_flag = 1;
		break;
	}
	if (ctr_list_flag == 0)
		pr_info("ctr list empty\n");

	if (ctr_list_flag == 1) {
		list_for_each_entry_safe (p_ctr, p_ctr_bak,
					  &(haptic_audio->ctr_list), list) {
			ctr_list_input_cnt = p_ctr->cnt;
			break;
		}
		list_for_each_entry_safe_reverse (
			p_ctr, p_ctr_bak, &(haptic_audio->ctr_list), list) {
			ctr_list_output_cnt = p_ctr->cnt;
			break;
		}
		if (ctr_list_input_cnt > ctr_list_output_cnt)
			ctr_list_diff_cnt =
				ctr_list_input_cnt - ctr_list_output_cnt;

		if (ctr_list_input_cnt < ctr_list_output_cnt)
			ctr_list_diff_cnt =
				32 + ctr_list_input_cnt - ctr_list_output_cnt;

		pr_info("ctr_list_input_cnt=%d,ctr_list_output_cnt=%d\n",
			ctr_list_input_cnt, ctr_list_output_cnt);
		if (ctr_list_diff_cnt > 2) {
			list_for_each_entry_safe_reverse (
				p_ctr, p_ctr_bak, &(haptic_audio->ctr_list),
				list) {
				if ((p_ctr->play == FS3001_HAPTIC_CMD_NULL) &&
				    (FS3001_HAPTIC_CMD_ENABLE ==
				     (FS3001_HAPTIC_CMD_HAPTIC & p_ctr->cmd))) {
					list_del(&p_ctr->list);
					kfree(p_ctr);
					ctr_list_del_cnt++;
				}
				if (ctr_list_del_cnt == ctr_list_diff_cnt)
					break;
			}
		}
	}

	//get the last data from list
	list_for_each_entry_safe_reverse (p_ctr, p_ctr_bak,
					  &(haptic_audio->ctr_list), list) {
		fs3001->haptic_audio.ctr.cnt = p_ctr->cnt;
		fs3001->haptic_audio.ctr.cmd = p_ctr->cmd;
		fs3001->haptic_audio.ctr.play = p_ctr->play;
		fs3001->haptic_audio.ctr.wavseq = p_ctr->wavseq;
		fs3001->haptic_audio.ctr.loop = p_ctr->loop;
		fs3001->haptic_audio.ctr.gain = p_ctr->gain;
		list_del(&p_ctr->list);
		kfree(p_ctr);
		break;
	}

	if (fs3001->haptic_audio.ctr.play) {
		pr_info("cnt=%d, cmd=%d, play=%d, wavseq=%d, loop=%d, gain=%d\n",
			fs3001->haptic_audio.ctr.cnt,
			fs3001->haptic_audio.ctr.cmd,
			fs3001->haptic_audio.ctr.play,
			fs3001->haptic_audio.ctr.wavseq,
			fs3001->haptic_audio.ctr.loop,
			fs3001->haptic_audio.ctr.gain);
	}

	command = fs3001->haptic_audio.ctr;
	mutex_unlock(&fs3001->haptic_audio.lock);

	mutex_lock(&fs3001->lock);
	if (READ_ONCE(fs3001->stopping) || !READ_ONCE(fs3001->hapstream_stop_flag)) {
		mutex_unlock(&fs3001->lock);
		goto unlock_control;
	}
#define AUDIO_STEP(operation) do { result = (operation); if (result) goto fail; } while (0)
	AUDIO_STEP(READ_ONCE(fs3001->rtp_irq_error));
	if (FS3001_HAPTIC_CMD_ENABLE ==
	    (FS3001_HAPTIC_CMD_HAPTIC & command.cmd)) {
		if (command.play == FS3001_HAPTIC_PLAY_ENABLE) {
			AUDIO_STEP(fs3001_haptic_stop(fs3001));
			AUDIO_STEP(fs3001_haptic_play_mode(fs3001, FS3001_HAPTIC_RAM_MODE));
			AUDIO_STEP(fs3001_haptic_set_wav_seq(fs3001, 0, command.wavseq));
			AUDIO_STEP(fs3001_haptic_set_wav_loop(fs3001, 0, command.loop));
			AUDIO_STEP(fs3001_haptic_set_gain(fs3001, command.gain));
			AUDIO_STEP(fs3001_haptic_start(fs3001));
		} else if (command.play == FS3001_HAPTIC_PLAY_STOP) {
			AUDIO_STEP(fs3001_haptic_stop(fs3001));
		} else if (command.play == FS3001_HAPTIC_PLAY_GAIN) {
			AUDIO_STEP(fs3001_haptic_set_gain(fs3001, command.gain));
		}
	}
#undef AUDIO_STEP
	WRITE_ONCE(fs3001->playback_error, 0);
	mutex_unlock(&fs3001->lock);
	goto unlock_control;
fail:
	fs3001_haptic_audio_off(fs3001);
	WRITE_ONCE(fs3001->playback_error, result);
	mutex_unlock(&fs3001->lock);
	hrtimer_cancel(&fs3001->haptic_audio.timer);
	mutex_lock(&fs3001->haptic_audio.lock);
	fs3001_haptic_audio_ctr_list_clear(&fs3001->haptic_audio);
	mutex_unlock(&fs3001->haptic_audio.lock);
unlock_control:
	mutex_unlock(&fs3001->audio_control);
}

/* The I2C sysfs group is published last and drained before clientdata is cleared. */
static struct fs3001 *fs3001_from_dev(struct device *dev)
{
	struct foursemi *foursemi = dev_get_drvdata(dev);

	return foursemi ? foursemi->fs3001 : NULL;
}

static void fs3001_queue_sysfs(struct fs3001 *fs, bool enabled)
{
	unsigned long flags;

	spin_lock_irqsave(&fs->producer_lock, flags);
	fs->led_request = false;
	fs->ff_pending = false;
	fs->ff_active_id = -1;
	fs->playback_generation++;
	fs->state = enabled;
	if (enabled)
		WRITE_ONCE(fs->rtp_irq_error, 0);
	atomic_set(&fs->exit_in_rtp_loop, !enabled);
	wake_up_all(&fs->wait_q);
	queue_work(fs->work_queue, &fs->long_vibrate_work);
	spin_unlock_irqrestore(&fs->producer_lock, flags);
}

struct fs3001_device_attribute {
	struct device_attribute attribute;
	ssize_t (*show)(struct device *, struct device_attribute *, char *);
	ssize_t (*store)(struct device *, struct device_attribute *, const char *, size_t);
	bool control;
	bool idle;
};

/* interface_lock owns sleepable callbacks; this flag closes the separate atomic
 * input publication path. Destructive diagnostics cannot invalidate an active
 * FF/sysfs request, and no new FF request can race a successful idle check.
 */
static int fs3001_control_claim(struct fs3001 *fs,
				 struct fs3001_device_attribute *entry)
{
	unsigned long flags;
	int result = 0;

	if (!entry->control)
		return 0;
	spin_lock_irqsave(&fs->producer_lock, flags);
	if (READ_ONCE(fs->stopping))
		result = -ENODEV;
	else if (entry->idle && (fs->state || fs->ff_pending || fs->ff_active_id >= 0 ||
		 READ_ONCE(fs->rtp_routine_on)))
		result = -EBUSY;
	else if (!READ_ONCE(fs->hardware_ready) && strcmp(entry->attribute.attr.name, "reset"))
		result = -EAGAIN;
	else
		fs->control_active = true;
	spin_unlock_irqrestore(&fs->producer_lock, flags);
	if (!result)
		cancel_work_sync(&fs->set_gain_work);
	return result;
}

static void fs3001_control_release(struct fs3001 *fs,
				   struct fs3001_device_attribute *entry)
{
	unsigned long flags;

	if (!entry->control)
		return;
	spin_lock_irqsave(&fs->producer_lock, flags);
	fs->control_active = false;
	spin_unlock_irqrestore(&fs->producer_lock, flags);
}

static ssize_t fs3001_sysfs_show(struct device *dev, struct device_attribute *attr,
				char *buf)
{
	struct fs3001_device_attribute *entry =
		container_of(attr, struct fs3001_device_attribute, attribute);
	struct fs3001 *fs = fs3001_from_dev(dev);
	ssize_t result;

	if (!fs)
		return -ENODEV;
	down_write(&fs->interface_lock);
	result = READ_ONCE(fs->stopping) ? -ENODEV :
		 !smp_load_acquire(&fs->hapstream_stop_flag) ? -EBUSY :
		 ((READ_ONCE(fs->audio_active) || READ_ONCE(fs->audio_stopping)) &&
		  strcmp(attr->attr.name, "haptic_audio")) ? -EBUSY :
		 fs3001_control_claim(fs, entry);
	if (!result) {
		result = entry->show ? entry->show(dev, attr, buf) : -EIO;
		fs3001_control_release(fs, entry);
	}
	up_write(&fs->interface_lock);
	return result;
}

static ssize_t fs3001_sysfs_store(struct device *dev, struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct fs3001_device_attribute *entry =
		container_of(attr, struct fs3001_device_attribute, attribute);
	struct fs3001 *fs = fs3001_from_dev(dev);
	ssize_t result;

	if (!fs)
		return -ENODEV;
	down_write(&fs->interface_lock);
	result = READ_ONCE(fs->stopping) ? -ENODEV :
		 !smp_load_acquire(&fs->hapstream_stop_flag) ? -EBUSY :
		 ((READ_ONCE(fs->audio_active) || READ_ONCE(fs->audio_stopping)) &&
		  strcmp(attr->attr.name, "haptic_audio")) ? -EBUSY :
		 fs3001_control_claim(fs, entry);
	if (!result) {
		result = entry->store ? entry->store(dev, attr, buf, count) : -EIO;
		fs3001_control_release(fs, entry);
	}
	up_write(&fs->interface_lock);
	return result;
}

/* One gate covers every published attribute, including hardware-reading shows. */
#define FS3001_DEVICE_ATTR(name, mode, read_fn, write_fn) \
	struct fs3001_device_attribute fs_attr_##name = { \
		.attribute = __ATTR(name, mode, fs3001_sysfs_show, fs3001_sysfs_store), \
		.show = read_fn, .store = write_fn, \
	}
#define FS3001_CONTROL_ATTR(name, mode, read_fn, write_fn, need_idle) \
	struct fs3001_device_attribute fs_attr_##name = { \
		.attribute = __ATTR(name, mode, fs3001_sysfs_show, fs3001_sysfs_store), \
		.show = read_fn, .store = write_fn, .control = true, .idle = need_idle, \
	}

// show lra f0, make a cont go to get f0 and cont f0, but only return f0(cont f0 not returned)
// Why set FTUNECFG (7Bh) to 0x90? Because the OSC corresponding to 0x90 is trimmed and accurate
//vibrate
// cat f0
// 1723
static ssize_t fs3001_f0_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	int result;

	pr_info("enter");

	mutex_lock(&fs3001->lock);

	result = fs3001_haptic_upload_lra(fs3001, FS3001_WRITE_ZERO);
	if (!result)
		result = fs3001_haptic_play_mode(fs3001, FS3001_HAPTIC_F0_DETECT_MODE);
	if (!result)
		result = fs3001_haptic_cont_get_f0(fs3001);

	mutex_unlock(&fs3001->lock);
	return result ? result : sysfs_emit(buf, "%d\n", fs3001->f0);
}

//show fs3001->f0 with f0_cali_data osc
//In this case, F0 is detected again with the new OSC after Cali, and the result obtained at this time should be F0_ref
//cat cali
//2350
static ssize_t fs3001_cali_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	int result;
	pr_info("enter\n");

	mutex_lock(&fs3001->lock);

	result = fs3001_haptic_upload_lra(fs3001, FS3001_F0_CALI);
	if (!result)
		result = fs3001_haptic_play_mode(fs3001, FS3001_HAPTIC_F0_DETECT_MODE);
	if (!result)
		result = fs3001_haptic_cont_get_f0(fs3001);
	mutex_unlock(&fs3001->lock);
	return result ? result : sysfs_emit(buf, "%d\n", fs3001->f0);
}

//Perform an F0 calibration
//echo 1 > cali   [hex is ok]
static ssize_t fs3001_cali_store(struct device *dev,
				 struct device_attribute *attr, const char *buf,
				 size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int val = 0;
	int rc = 0;
	pr_info("enter\n");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0)
		return rc;
	if (val) {
		mutex_lock(&fs3001->lock);
		rc = fs3001_haptic_f0_calibration(fs3001);
		mutex_unlock(&fs3001->lock);
		if (rc)
			return rc;
	}
	return count;
}

//Show fs3001->f0_cali_data
//cat f0_save
//f0_cali_data = 0x83
static ssize_t fs3001_f0_save_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	ssize_t len = 0;
	pr_info("enter\n");

	len += snprintf(buf + len, PAGE_SIZE - len, "f0_cali_data = 0x%02X\n",
			fs3001->f0_cali_data);

	return len;
}

//show fs3001->dts_info.fs3001_f0_cali_mode
//cat cali_mode
//cali_mode = 0
static ssize_t fs3001_cali_mode_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	ssize_t len = 0;
	pr_info("enter\n");

	len += snprintf(buf + len, PAGE_SIZE - len, "cali_mode = %d\n",
			fs3001->dts_info.fs3001_f0_cali_mode);
	return len;
}

//set cali_mode
//cat cali_mode
//cali_mode = 0
//echo 1 > cali_mode		[hex is ok:echo 0x01 > cali_mode ]
//cali_mode = 1
static ssize_t fs3001_cali_mode_store(struct device *dev,
				      struct device_attribute *attr,
				      const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int val = 0;
	int rc = 0;
	pr_info("enter\n");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0)
		return rc;
	if (val > FS3001_F0_CALI_MODE_FORMULA)
		return -EINVAL;

	mutex_lock(&fs3001->lock);
	if (val == 0 || val == 1) {
		fs3001->dts_info.fs3001_f0_cali_mode = val;
	} else {
		pr_err("%s:input value out of range (val=%d, should be 0 or 1)\n",
		       FSERROR, val);
	}

	mutex_unlock(&fs3001->lock);

	return count;
}

//set fs3001->f0_cali_data
//cat f0_save
//f0_cali_data = 0x83
//echo 144>f0_save		[hex is ok: echo 0x90 > f0_save		]
//cat f0_save
//f0_cali_data = 0x90
static ssize_t fs3001_f0_save_store(struct device *dev,
				    struct device_attribute *attr,
				    const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int val = 0;
	int rc = 0;
	pr_info("enter\n");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0)
		return rc;
	if (!val || val >= U8_MAX)
		return -ERANGE;
	mutex_lock(&fs3001->lock);
	fs3001->f0_cali_data = val;
	mutex_unlock(&fs3001->lock);
	return count;
}

//Show fs3001->osc_cali_data
//cat osc_save
//osc_cali_data = 0x90
static ssize_t fs3001_osc_save_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	ssize_t len = 0;
	pr_info("enter\n");

	len += snprintf(buf + len, PAGE_SIZE - len, "osc_cali_data = 0x%02X\n",
			fs3001->osc_cali_data);

	return len;
}

//set fs3001->osc_cali_data
//cat osc_save
//osc_cali_data = 0x90
//echo 143 > osc_save    [hex is ok: echo 0x8f > osc_save]
//cat osc_save
//osc_cali_data = 0x8F
static ssize_t fs3001_osc_save_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int val = 0;
	int rc = 0;
	pr_info("enter\n");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0)
		return rc;
	if (!val || val >= U8_MAX)
		return -ERANGE;
	mutex_lock(&fs3001->lock);
	fs3001->osc_cali_data = val;
	mutex_unlock(&fs3001->lock);
	return count;
}

//show f0_ref
//cat f0_ref
//f0_ref = 2350
static ssize_t fs3001_f0_ref_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	ssize_t len = 0;
	pr_info("enter\n");

	len += snprintf(buf + len, PAGE_SIZE - len, "f0_ref = %d\n",
			fs3001->dts_info.fs3001_f0_ref);
	return len;
}

//set f0_ref[generally, after this step, we need to call "echo 1 > cali" to calibrate the motor again]
//cat f0_ref
//f0_ref = 2350
//echo 2222 > f0_ref		[hex is ok:echo 0x8AE > f0_ref ]
//f0_ref = 2222
static ssize_t fs3001_f0_ref_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int val = 0;
	int rc = 0;
	pr_info("enter\n");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0)
		return rc;
	if (!val || val > FS3001_BASE_FRE * 10 ||
	    FS3001_BASE_FRE * 10 / val > U16_MAX)
		return -ERANGE;

	mutex_lock(&fs3001->lock);
	fs3001->dts_info.fs3001_f0_ref = val;
	mutex_unlock(&fs3001->lock);

	return count;
}

//play a 10s rtp file, then get fs3001->microsecond
//compare fs3001->microsecond and theory_time, get fs3001->osc_cali_data and set this value to osc
//cat osc_cali
//osc_cali_data = 0x90
//echo 1 > osc_cali
//cat osc_cali
//osc_cali_data = 0x90
static ssize_t fs3001_osc_cali_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int val = 0;
	u8 saved;
	int rc = 0;
	pr_info("enter\n");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0)
		return rc;
	if (val != 1 && val != 2)
		return -EINVAL;
	mutex_lock(&fs3001->lock);
	WRITE_ONCE(fs3001->osc_cali_run, 1);
	rc = fs3001_i2c_read(fs3001, FS3001_FTUNECFG, &saved);
	if (rc >= 0) {
		rc = fs3001_haptic_upload_lra(fs3001,
			val == 1 ? FS3001_WRITE_ZERO : FS3001_OSC_CALI);
		if (!rc)
			rc = fs3001_rtp_osc_calibration(fs3001);
		if (!rc && val == 1)
			rc = fs3001_rtp_trim_lra_calibration(fs3001);
		if (rc)
			fs3001_i2c_write(fs3001, FS3001_FTUNECFG, saved);
	}
	WRITE_ONCE(fs3001->osc_cali_run, 0);
	//osc calibration flag end, other behaviors are permitted
	mutex_unlock(&fs3001->lock);

	return rc ? rc : count;
}

static ssize_t fs3001_state_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);

	return snprintf(buf, PAGE_SIZE, "%d\n", fs3001->state);
}

static ssize_t fs3001_state_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	/* Stock exposes a read-only state with a reserved, inert store callback. */
	return -EOPNOTSUPP;
}

//show fs3001->activate_mode and fs3001->state
//cat activate
//fs3001->activate = 3 fs3001->state=0
static ssize_t fs3001_activate_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);

	pr_info("enter");

	//For now nothing to show
	return snprintf(buf, PAGE_SIZE,
			"fs3001->activate_mode = %d fs3001->state=%d\n",
			fs3001->activate_mode, fs3001->state);
}

//schedule_work(&fs3001->long_vibrate_work);-->fs3001_long_vibrate_work_routine
// By setting FS3001 ->duration, you can control the duration of RAM loop playback
//echo 2000 > duration   set 2000ms
//echo 3 > activate_mode    [hex is ok:echo 0x02 > activate_mode]
//echo 1 > activate			[hex is ok:echo 0x01 > activate]

//enum fs3001_haptic_activate_mode {
//	FS3001_HAPTIC_ACTIVATE_RAM_MODE = 0,
//	FS3001_HAPTIC_ACTIVATE_CONT_MODE = 1,
//    FS3001_HAPTIC_ACTIVATE_RTP_MODE = 2,
//	FS3001_HAPTIC_ACTIVATE_RAM_LOOP_MODE = 3,
//};

static ssize_t fs3001_activate_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int val = 0;
	int rc = 0;

	pr_info("enter");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0) {
		pr_err("%s:kstrtouint fail\n", FSERROR);
		return rc;
	}

	pr_info("value=%d\n", val);
	if (val != 0 && val != 1) {
		pr_err("%s:fs3001_activate_store value must be 0 or 1\n",
		       FSERROR);
		return -EINVAL;
	}
	if (!val) {
		fs3001_queue_sysfs(fs3001, false);
		return count;
	}
	if (!READ_ONCE(fs3001->hardware_ready) || !READ_ONCE(fs3001->ram_init))
		return -EAGAIN;

	mutex_lock(&fs3001->lock);
	hrtimer_cancel(&fs3001->timer);
	fs3001_queue_sysfs(fs3001, true);
	mutex_unlock(&fs3001->lock);
	return count;
}

//show fs3001->activate_mode
//cat activate_mode
//fs3001->activate_mode = 2
static ssize_t fs3001_activate_mode_show(struct device *dev,
					 struct device_attribute *attr,
					 char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	pr_info("enter\n");

	return snprintf(buf, PAGE_SIZE, "fs3001->activate_mode = %d\n",
			fs3001->activate_mode);
}

//echo 2 > activate_mode			//set fs3001->activate_mode
//cat activate_mode
//fs3001->activate_mode = 2			[hex is ok:echo 0x02 > activate_mode]

//enum fs3001_haptic_activate_mode {
//	FS3001_HAPTIC_ACTIVATE_RAM_MODE = 0,
//	FS3001_HAPTIC_ACTIVATE_CONT_MODE = 1,
//    FS3001_HAPTIC_ACTIVATE_RTP_MODE = 2,
//	FS3001_HAPTIC_ACTIVATE_RAM_LOOP_MODE = 3,
//};

static ssize_t fs3001_activate_mode_store(struct device *dev,
					  struct device_attribute *attr,
					  const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int val = 0;
	int rc = 0;
	pr_info("enter\n");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0) {
		pr_err("%s:input value out of range\n", FSERROR);
		return rc;
	}
	if (val > FS3001_HAPTIC_ACTIVATE_RAM_LOOP_MODE)
		return -EINVAL;

	mutex_lock(&fs3001->lock);
	fs3001->activate_mode = val;
	mutex_unlock(&fs3001->lock);
	return count;
}

// Just show tracking F0 (no vibration), only read the register and get tracking F0
//cat cont
//1723 (Because can't handle decimals, need to divide the result by 10)

static ssize_t fs3001_cont_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	int result;

	mutex_lock(&fs3001->lock);
	result = fs3001_haptic_read_cont_f0(fs3001);
	if (!result)
		result = sysfs_emit(buf, "%d\n", fs3001->cont_f0);
	mutex_unlock(&fs3001->lock);
	return result;
}

// Make a cont go
//echo 1 > cont
static ssize_t fs3001_cont_store(struct device *dev,
				 struct device_attribute *attr, const char *buf,
				 size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int val = 0;
	int rc = 0;

	pr_info("enter");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0)
		return rc;

	if (val > 1)
		return -EINVAL;
	if (val && (!READ_ONCE(fs3001->hardware_ready) || !READ_ONCE(fs3001->ram_init)))
		return -EAGAIN;
	mutex_lock(&fs3001->lock);
	if (val)
		fs3001->activate_mode = FS3001_HAPTIC_ACTIVATE_CONT_MODE;
	fs3001_queue_sysfs(fs3001, val);
	mutex_unlock(&fs3001->lock);
	return count;
}

// Displays the number of transmitted bytes of the current RTP fs3001-> rtp_cnt
//cat rtp
//rtp_cnt = 0
//echo 172 > rtp
//cat rtp
//rtp_cnt = 37376    //it's playing, so it can show a not zero number
//cat rtp
//rtp_cnt = 0			//The rtp playing is over, so it shows 0
static ssize_t fs3001_rtp_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	ssize_t len = 0;
	pr_info("enter\n");

	len += snprintf(buf + len, PAGE_SIZE - len, "rtp_cnt = %d\n",
			fs3001->rtp_cnt);
	return len;
}

//example:echo 41 > rtp [hex is ok: echo 0x29 > rtp]
// Play an RTP
//sizeof(fs3001_rtp_name) / FS3001_RTP_NAME_MAX is total rtp files number 173(0--172)
static ssize_t fs3001_rtp_store(struct device *dev,
				struct device_attribute *attr, const char *buf,
				size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int val = 0;
	int rc = 0;
	pr_info("enter\n");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0) {
		pr_err("%s:kstrtouint fail\n", FSERROR);
		return rc;
	}
	if (val >= ARRAY_SIZE(fs3001_rtp_name))
		return -EINVAL;
	mutex_lock(&fs3001->lock);
	if (READ_ONCE(fs3001->stopping)) {
		mutex_unlock(&fs3001->lock);
		return -ENODEV;
	}
	fs3001->rtp_file_num = val;
	fs3001->activate_mode = FS3001_HAPTIC_ACTIVATE_RTP_MODE;
	fs3001_queue_sysfs(fs3001, true);
	mutex_unlock(&fs3001->lock);
	return count;
}

// Display all register contents
//cat register
static ssize_t fs3001_reg_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	ssize_t len = 0;
	unsigned char i = 0;
	unsigned char reg_val = 0;
	int result, cleanup;

	pr_info("enter");
	mutex_lock(&fs3001->lock);
	result = fs3001_haptic_enable_key(fs3001, true);
	for (i = 0; !result && i <= FS3001_REG_MAX; i++) {
		result = fs3001_i2c_read(fs3001, i, &reg_val);
		if (result)
			break;
		if ((i + 1) % 8 == 0) {
			len += sysfs_emit_at(buf, len,
					"0x%02X=0x%02X\n", i, reg_val);
		} else {
			len += sysfs_emit_at(buf, len,
					"0x%02X=0x%02X ", i, reg_val);
		}
	}
	cleanup = fs3001_haptic_enable_key(fs3001, false);
	if (!result)
		result = cleanup;
	if (cleanup)
		fs3001->ram_init = 0;
	mutex_unlock(&fs3001->lock);
	return result ? result : len;
}

static int fs3001_raw_register_allowed(unsigned int address)
{
	if (address > FS3001_REG_MAX)
		return -ERANGE;
	/* These operations belong to reset, verified RAM, streaming or the owned
	 * playback worker, not an untracked debug transaction. OTP is never a
	 * runtime sysfs programming interface.
	 */
	if (address == FS3001_PWRCTRL || address == FS3001_OPCTRL ||
	    address == FS3001_ACCKEY || address == FS3001_RAMACC ||
	    (address >= FS3001_RTPWDATA && address <= FS3001_WFSBASE_H) ||
	    address >= FS3001_OTPPG0W0B0)
		return -EOPNOTSUPP;
	return 0;
}

/* Caller owns lock; the complete batch has already been validated. */
static int fs3001_raw_register_write(struct fs3001 *fs, u8 address, u8 value)
{
	int result = fs3001_haptic_enable_key(fs, true);
	int cleanup;

	if (!result)
		result = fs3001_i2c_write(fs, address, value);
	cleanup = fs3001_haptic_enable_key(fs, false);
	if (!result)
		result = cleanup;
	if (result)
		fs->ram_init = 0;
	return result;
}

//set a register  [only hex]
//echo 9 2 > register  (set 0x2 to address 0x9)
static ssize_t fs3001_reg_store(struct device *dev,
				struct device_attribute *attr, const char *buf,
				size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int databuf[2] = { 0, 0 };
	int result;

	result = fs3001_parse_hex_fields(buf, count, databuf, 2, U8_MAX);
	if (result)
		return result;
	result = fs3001_raw_register_allowed(databuf[0]);
	if (result)
		return result;
	mutex_lock(&fs3001->lock);
	result = fs3001_raw_register_write(fs3001, databuf[0], databuf[1]);
	mutex_unlock(&fs3001->lock);
	return result ? result : count;
}

//set multi registers  [only hex]
//echo abcd 1234 ffff ffff ffff ffff ffff ffff ffff ffff  > registers  (set 0xcd to address 0xab, set 0x34 to address 0x12
//reg count must be 10, ffff is dull commnd
static ssize_t fs3001_regs_store(struct device *dev,
				 struct device_attribute *attr, const char *buf,
				 size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int databuf[10] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
	unsigned int i;
	int result;

	result = fs3001_parse_hex_fields(buf, count, databuf, ARRAY_SIZE(databuf), U16_MAX);
	if (result)
		return result;
	/* Validate the entire batch before even the first I2C transaction. */
	for (i = 0; i < ARRAY_SIZE(databuf); i++) {
		if (databuf[i] == U16_MAX)
			continue;
		result = fs3001_raw_register_allowed(databuf[i] >> 8);
		if (result)
			return result;
	}
	mutex_lock(&fs3001->lock);
	for (i = 0; i < ARRAY_SIZE(databuf); i++) {
		if (databuf[i] == U16_MAX)
			continue;
		result = fs3001_raw_register_write(fs3001, databuf[i] >> 8, databuf[i] & 255);
		if (result)
			break;
	}
	mutex_unlock(&fs3001->lock);
	return result ? result : count;
}

//show fs3001->dts_info.fs3001_reg_inits contents
//cat reg_inits
//0x927000
//0x934003
//0x5f7080
//0xffffff
//0xffffff
//0xffffff
//0xffffff
//0xffffff
//0xffffff
//0xffffff

//0x5f0001			write 0x01 to 0x5f, start bit=0, len=1(0x1->bit0)
//0x5f3403			write 0x03 to 0x5f, start bit=4, len=4(0x3->bit7-4)
//0x5f7080			write 0x80 to 0x5f, start bit=0, len=8(0x80->bit7-0)

static ssize_t fs3001_reg_inits_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	ssize_t len = 0;
	int i = 0;
	pr_info("enter\n");
	for (i = 0; i < ARRAY_SIZE(fs3001->dts_info.fs3001_reg_inits); i++) {
		len += snprintf(buf + len, PAGE_SIZE - len, "0x%x\n",
				fs3001->dts_info.fs3001_reg_inits[i]);
	}

	return len;
}

// show duration and fs3001->timer remaining
//cat duration
//fs3001->timer remaining = 0, fs3001->duration = 2000
static ssize_t fs3001_duration_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	ktime_t time_rem;
	s64 time_ms = 0;

	pr_info("enter");

	// If the current timer is in active state
	if (hrtimer_active(&fs3001->timer)) {
		time_rem = hrtimer_get_remaining(&fs3001->timer);
		time_ms = ktime_to_ms(time_rem);
	}
	return snprintf(
		buf, PAGE_SIZE,
		"fs3001->timer remaining = %lld, fs3001->duration = %d\n",
		time_ms, fs3001->duration);
}

// By setting FS3001 ->duration, you can control the duration of RAM loop playback
//enum fs3001_haptic_activate_mode {
//	FS3001_HAPTIC_ACTIVATE_RAM_MODE = 0,
//	FS3001_HAPTIC_ACTIVATE_CONT_MODE = 1,
//    FS3001_HAPTIC_ACTIVATE_RTP_MODE = 2,
//	FS3001_HAPTIC_ACTIVATE_RAM_LOOP_MODE = 3,
//};
//echo 2000 > duration   set 2000ms [hex is ok:echo 0xff > duration]
//echo 3 > activate_mode
//echo 1 > activate
static ssize_t fs3001_duration_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int val = 0;
	int rc = 0;

	pr_info("enter");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0)
		return rc;
	if (val > INT_MAX)
		return -ERANGE;
	//setting 0 on duration is NOP for now
	if (val <= 0)
		return count;

	//zzzz need to add this function in some platforms[fs3001_haptic_play_effect_seq-->fs3001_haptic_set_repeat_wav_seq]
	//fs3001_haptic_duration_ram_play_config(fs3001,val);
	mutex_lock(&fs3001->lock);
	fs3001->duration = val;
	mutex_unlock(&fs3001->lock);
	return count;
}

//show current seq
//cat seq
//seq1: 0x01
//seq2: 0x00
//seq3: 0x00
//seq4: 0x00
//seq5: 0x00
//seq6: 0x00
//seq7: 0x00
//seq8: 0x00
static ssize_t fs3001_seq_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	size_t count = 0;
	u8 sequence[FS3001_SEQUENCER_SIZE];
	unsigned int i;
	int result = 0;

	mutex_lock(&fs3001->lock);
	for (i = 0; i < FS3001_SEQUENCER_SIZE; i++) {
		result = fs3001_i2c_read(fs3001, FS3001_WFSCFG1 + i, &sequence[i]);
		if (result)
			break;
		sequence[i] &= 0x7f;
		count += sysfs_emit_at(buf, count, "seq%d: 0x%02x\n", i + 1, sequence[i]);
	}
	if (!result)
		memcpy(fs3001->seq, sequence, sizeof(sequence));
	mutex_unlock(&fs3001->lock);
	return result ? result : count;
}

//[only hex]
// Set seq. Note that the first parameter ranges from 0 to 7
//cat seq
//seq1: 0x01
//seq2: 0x00
//seq3: 0x00
//seq4: 0x00
//seq5: 0x00
//seq6: 0x00
//seq7: 0x00
//seq8: 0x00
//echo 1 1f > seq
//cat seq
//seq1: 0x01
//seq2: 0x1f
//seq3: 0x00
//seq4: 0x00
//seq5: 0x00
//seq6: 0x00
//seq7: 0x00
//seq8: 0x00

static ssize_t fs3001_seq_store(struct device *dev,
				struct device_attribute *attr, const char *buf,
				size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int databuf[2] = { 0, 0 };
	int result = fs3001_parse_hex_fields(buf, count, databuf, 2, 127);

	if (result)
		return result;
	if (databuf[0] >= FS3001_SEQUENCER_SIZE)
		return -EINVAL;
	mutex_lock(&fs3001->lock);
	result = fs3001_haptic_set_wav_seq(fs3001, databuf[0], databuf[1]);
	if (!result)
		fs3001->seq[databuf[0]] = databuf[1];
	else
		fs3001->ram_init = 0;
	mutex_unlock(&fs3001->lock);
	return result ? result : count;
}

//[only hex]
// Cat loop displays the value of 8 RAM play loops
//seq1_loop = 0x0f
//seq2_loop = 0x00
//seq3_loop = 0x00
//seq4_loop = 0x00
//seq5_loop = 0x00
//seq6_loop = 0x00
//seq7_loop = 0x00
//seq8_loop = 0x00
static ssize_t fs3001_loop_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	size_t count = 0;
	u8 loops[FS3001_SEQUENCER_SIZE], reg_val;
	unsigned int i;
	int result = 0;

	mutex_lock(&fs3001->lock);
	for (i = 0; i < FS3001_SEQUENCER_LOOP_SIZE; i++) {
		result = fs3001_i2c_read(fs3001, FS3001_WFSLOOP1 + i, &reg_val);
		if (result)
			break;
		loops[i * 2] = reg_val & 15;
		loops[i * 2 + 1] = reg_val >> 4;

		count += sysfs_emit_at(buf, count,
				  "seq%d_loop = 0x%02x\n", i * 2 + 1,
				  loops[i * 2]);
		count += sysfs_emit_at(buf, count,
				  "seq%d_loop = 0x%02x\n", i * 2 + 2,
				  loops[i * 2 + 1]);
	}
	if (!result)
		memcpy(fs3001->loop, loops, sizeof(loops));
	mutex_unlock(&fs3001->lock);
	return result ? result : count;
}

// Set loop. Note that the first parameter ranges from 0 to 7
//Cat loop
//seq1_loop = 0x0f
//seq2_loop = 0x00
//seq3_loop = 0x00
//seq4_loop = 0x00
//seq5_loop = 0x00
//seq6_loop = 0x00
//seq7_loop = 0x00
//seq8_loop = 0x00
//echo 1 e > loop
//cat loop
//seq1_loop = 0x0f
//seq2_loop = 0x0e
//seq3_loop = 0x00
//seq4_loop = 0x00
//seq5_loop = 0x00
//seq6_loop = 0x00
//seq7_loop = 0x00
//seq8_loop = 0x00
static ssize_t fs3001_loop_store(struct device *dev,
				 struct device_attribute *attr, const char *buf,
				 size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int databuf[2] = { 0, 0 };
	int result = fs3001_parse_hex_fields(buf, count, databuf, 2, 15);

	if (result)
		return result;
	if (databuf[0] >= FS3001_SEQUENCER_SIZE)
		return -EINVAL;
	mutex_lock(&fs3001->lock);
	result = fs3001_haptic_set_wav_loop(fs3001, databuf[0], databuf[1]);
	if (!result)
		fs3001->loop[databuf[0]] = databuf[1];
	else
		fs3001->ram_init = 0;
	mutex_unlock(&fs3001->lock);
	return result ? result : count;
}

//show seq1
//cat index
//index = 1

static ssize_t fs3001_index_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned char reg_val = 0;
	int result;

	mutex_lock(&fs3001->lock);
	result = fs3001_i2c_read(fs3001, FS3001_WFSCFG1, &reg_val);
	if (!result)
		result = sysfs_emit(buf, "index = %d\n", reg_val & 127);
	mutex_unlock(&fs3001->lock);
	return result;
}

// Set seq1 and set loop1 to 0xf
//cat index
//index = 1
//echo 2 > index [hex is ok:echo 0x02 > index]
//cat index
//index = 2
//cat loop
//seq1_loop = 0x0f
//seq2_loop = 0x00
//seq3_loop = 0x00
//seq4_loop = 0x00
//seq5_loop = 0x00
//seq6_loop = 0x00
//seq7_loop = 0x00
//seq8_loop = 0x00
static ssize_t fs3001_index_store(struct device *dev,
				  struct device_attribute *attr,
				  const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int val = 0;
	int rc = 0;
	pr_info("enter\n");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0) {
		pr_err("%s:input value out of range\n", FSERROR);
		return rc;
	}

	if (val > 127)
		return -ERANGE;
	mutex_lock(&fs3001->lock);
	rc = fs3001_haptic_set_repeat_wav_seq(fs3001, val);
	mutex_unlock(&fs3001->lock);
	return rc ? rc : count;
}

// Display the SRAM size
//cat sram_size
//sram_size = 3K
static ssize_t fs3001_sram_size_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	pr_info("enter\n");
	return snprintf(buf, PAGE_SIZE, "sram_size = 3K\n");
}

// Display the Settings of the GAIN (register FS3001 GAINCFG)
//cat gain
//0x80
static ssize_t fs3001_gain_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	unsigned char reg = 0;
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	int result;

	mutex_lock(&fs3001->lock);
	result = fs3001_i2c_read(fs3001, FS3001_GAINCFG, &reg);
	if (!result)
		result = sysfs_emit(buf, "0x%02X\n", reg);
	mutex_unlock(&fs3001->lock);
	return result;
}

// set GAIN to FS3001 -> GAIN, but there is a conversion process (voltage compensation factor)
//cat gain
//0x80
//echo 126 > gain		[hex is ok: echo 0x7E > gain]
//cat gain
//0x7E
static ssize_t fs3001_gain_store(struct device *dev,
				 struct device_attribute *attr, const char *buf,
				 size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int val = 0;
	int rc = 0;
	pr_info("enter\n");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0) {
		return rc;
	}

	pr_info("value=%d\n", val);
	if (val >= 0x80)
		val = 0x80;
	mutex_lock(&fs3001->lock);
	rc = fs3001_haptic_set_gain(fs3001, val);
	if (!rc)
		fs3001->gain = val;
	else
		fs3001->ram_init = 0;
	mutex_unlock(&fs3001->lock);
	return rc ? rc : count;
}

// Display the contents of the RAM bin (read from RAM, not directly read from the bin file)
//cat ram_update
//haptic_ram len = 893
//...
//...
static ssize_t fs3001_ram_update_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int i, payload, shown;
	ssize_t length = 0;
	u8 value;
	int result, cleanup;

	mutex_lock(&fs3001->lock);
	if (!fs3001->ram_init || fs3001->ram.len <= FS3001_RAM_HEADER ||
	    fs3001->ram.base_addr >= FS3001_RAM_LIMIT ||
	    fs3001->ram.len - FS3001_RAM_HEADER > FS3001_RAM_LIMIT - fs3001->ram.base_addr) {
		result = -EAGAIN;
		goto out;
	}
	payload = fs3001->ram.len - FS3001_RAM_HEADER;
	result = fs3001_haptic_stop(fs3001);
	if (!result)
		result = fs3001_haptic_play_mode(fs3001, FS3001_HAPTIC_RAM_MODE);
	if (!result)
		result = fs3001_haptic_raminit(fs3001, true);
	if (!result)
		result = fs3001_i2c_write_bits_1(fs3001, FS3001_RAMADDR_H,
					 fs3001->ram.base_addr >> 8, 3, 0);
	if (!result)
		result = fs3001_i2c_write(fs3001, FS3001_RAMADDR_L, fs3001->ram.base_addr & 255);
	length = sysfs_emit(buf, "haptic_ram len = %d\n", fs3001->ram.len);
	/* sysfs supplies one page, not an unbounded firmware-size output buffer. */
	shown = min_t(unsigned int, payload, (PAGE_SIZE - length - 32) / 3);
	for (i = 0; !result && i < shown; i++) {
		result = fs3001_i2c_read(fs3001, FS3001_RAMRDATA, &value);
		if (result >= 0) {
			length += sysfs_emit_at(buf, length, "%02X%c", value,
					       (i + 1) % 16 ? ',' : '\n');
			result = 0;
		}
	}
	if (shown < payload)
		length += sysfs_emit_at(buf, length, "\n[truncated]\n");
	else
		length += sysfs_emit_at(buf, length, "\n");
	cleanup = fs3001_haptic_raminit(fs3001, false);
	if (!result)
		result = cleanup;
out:
	mutex_unlock(&fs3001->lock);
	return result ? result : length;
}

// Reload the RAM bin file
//echo 1 > ram_update
static ssize_t fs3001_ram_update_store(struct device *dev,
				       struct device_attribute *attr,
				       const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int val = 0;
	int rc = 0;
	pr_info("enter\n");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0)
		return rc;
	if (val) {
		rc = fs3001_ram_update(fs3001);
		if (rc)
			return rc;
	}
	return count;
}

//show fs3001->dts_info.fs3001_vbat_mode
//cat vbat_mode
//vbat_mode = 0
static ssize_t fs3001_vbat_mode_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	ssize_t len = 0;
	pr_info("enter\n");

	len += snprintf(buf + len, PAGE_SIZE - len, "vbat_mode = %d\n",
			fs3001->dts_info.fs3001_vbat_mode);

	return len;
}

//0:disable
//1:play enable(software gain)+brake disable
//2:play enable(register configuration)+brake disable
//3:play enable(auto-detected)+brake disable
//4:play enable+brake enable (register configuration)
//5:play enable+brake enable (auto-detected)

//set fs3001->dts_info.fs3001_vbat_mode
//cat vbat_mode
//vbat_mode = 0
//echo 1 > vbat_mode   [hex is ok]
//cat vbat_mode
//vbat_mode = 1
static ssize_t fs3001_vbat_mode_store(struct device *dev,
				      struct device_attribute *attr,
				      const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int val = 0;
	int rc = 0;
	pr_info("enter\n");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0)
		return rc;
	if (val > FS3001_HAPTIC_VBAT_COMP_PLAY_AUTO_BRK_ENABLE)
		return -EINVAL;

	mutex_lock(&fs3001->lock);
	fs3001->dts_info.fs3001_vbat_mode = val;
	mutex_unlock(&fs3001->lock);

	return count;
}

//show fs3001_cont_drv1_lvl£¬fs3001_cont_drv2_lvl
//cat cont_drv_lvl
//cont_drv1_lvl = 0x7F
//cont_drv2_lvl = 0x36
static ssize_t fs3001_cont_drv_lvl_show(struct device *dev,
					struct device_attribute *attr,
					char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	ssize_t len = 0;
	pr_info("enter\n");

	len += snprintf(buf + len, PAGE_SIZE - len, "cont_drv1_lvl = 0x%02X\n",
			fs3001->dts_info.fs3001_cont_drv1_lvl);
	len += snprintf(buf + len, PAGE_SIZE - len, "cont_drv2_lvl = 0x%02X\n",
			fs3001->dts_info.fs3001_cont_drv2_lvl);
	return len;
}

//[only hex]
//set fs3001_cont_drv1_lvl£¬fs3001_cont_drv2_lvl
//cat cont_drv_lvl
//cont_drv1_lvl = 0x7F
//cont_drv2_lvl = 0x36
//echo 0x7f 044 > cont_drv_lvl
//cat cont_drv_lvl
//cont_drv1_lvl = 0x7F
//cont_drv2_lvl = 0x44
static ssize_t fs3001_cont_drv_lvl_store(struct device *dev,
					 struct device_attribute *attr,
					 const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int databuf[2] = { 0, 0 };
	int result = fs3001_parse_hex_fields(buf, count, databuf, 2, U8_MAX);

	if (result)
		return result;
	mutex_lock(&fs3001->lock);
	result = fs3001_write_pair(fs3001, FS3001_DRVCFG1, databuf[0], FS3001_DRVCFG2, databuf[1]);
	if (!result) {
		fs3001->dts_info.fs3001_cont_drv1_lvl = databuf[0];
		fs3001->dts_info.fs3001_cont_drv2_lvl = databuf[1];
	}
	mutex_unlock(&fs3001->lock);
	return result ? result : count;
}

//show cont_drv1_time£¬cont_drv2_time
//cat cont_drv_time
//cont_drv1_lvl = 0x04
//cont_drv2_time = 0x14
static ssize_t fs3001_cont_drv_time_show(struct device *dev,
					 struct device_attribute *attr,
					 char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	ssize_t len = 0;
	pr_info("enter\n");

	len += snprintf(buf + len, PAGE_SIZE - len, "cont_drv1_time = 0x%02X\n",
			fs3001->dts_info.fs3001_cont_drv1_time);
	len += snprintf(buf + len, PAGE_SIZE - len, "cont_drv2_time = 0x%02X\n",
			fs3001->dts_info.fs3001_cont_drv2_time);
	return len;
}

//[only hex]
//set cont_drv1_time£¬cont_drv2_time
//cat cont_drv_time
//cont_drv1_lvl = 0x04
//cont_drv2_time = 0x14
//echo 4 6 > cont_drv_time
//cont_drv1_time = 0x04
//cont_drv2_time = 0x06
static ssize_t fs3001_cont_drv_time_store(struct device *dev,
					  struct device_attribute *attr,
					  const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int databuf[2] = { 0, 0 };
	int result = fs3001_parse_hex_fields(buf, count, databuf, 2, U8_MAX);

	if (result)
		return result;
	mutex_lock(&fs3001->lock);
	result = fs3001_write_pair(fs3001, FS3001_DRVCFG3, databuf[0], FS3001_DRVCFG4, databuf[1]);
	if (!result) {
		fs3001->dts_info.fs3001_cont_drv1_time = databuf[0];
		fs3001->dts_info.fs3001_cont_drv2_time = databuf[1];
	}
	mutex_unlock(&fs3001->lock);
	return result ? result : count;
}

//show fs3001->dts_info.fs3001_brk_times
//cat cont_brk_times
//cont_brk_times = 0x06
static ssize_t fs3001_brk_times_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	ssize_t len = 0;
	pr_info("enter\n");

	len += snprintf(buf + len, PAGE_SIZE - len, "brk_times = 0x%02X\n",
			fs3001->dts_info.fs3001_brk_times);
	return len;
}

//[only hex]
//set brk cont brk times
//cat brk_times
//brk_times = 0x06
//echo 5 > brk_times
//brk_times = 0x05
static ssize_t fs3001_brk_times_store(struct device *dev,
				      struct device_attribute *attr,
				      const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int databuf[1] = { 0 };
	int result = fs3001_parse_hex_fields(buf, count, databuf, 1, U8_MAX);

	if (result)
		return result;
	mutex_lock(&fs3001->lock);
	result = fs3001_i2c_write(fs3001, FS3001_BRKCFG5, databuf[0]);
	if (!result)
		fs3001->dts_info.fs3001_brk_times = databuf[0];
	else
		fs3001->ram_init = 0;
	mutex_unlock(&fs3001->lock);
	return result ? result : count;
}

//show  the current battery voltage
//cat vbat_monitor
//vbat_monitor = 3433
static ssize_t fs3001_vbat_monitor_show(struct device *dev,
					struct device_attribute *attr,
					char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	int result;
	pr_info("enter\n");

	mutex_lock(&fs3001->lock);
	result = fs3001_haptic_get_vbat(fs3001);
	if (!result)
		result = sysfs_emit(buf, "vbat_monitor = %d\n", fs3001->vbat);
	mutex_unlock(&fs3001->lock);

	return result;
}

//show lra_resistance
//cat lra_resistance
//lra_resistance = 226
static ssize_t fs3001_lra_resistance_show(struct device *dev,
					  struct device_attribute *attr,
					  char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	bool switch_gain;
	u8 gain;
	unsigned int offset;
	int result, cleanup;

	mutex_lock(&fs3001->lock);
	offset = fs3001->offset;
	switch_gain = fs3001->dts_info.fs3001_lr_pgagain != fs3001->dts_info.fs3001_brk_pgagain;
	result = fs3001_i2c_read(fs3001, FS3001_PGACTRL, &gain);
	if (result)
		goto out;
	if (switch_gain) {
		result = fs3001_haptic_set_pgagain(fs3001, fs3001->dts_info.fs3001_lr_pgagain);
		if (!result)
			result = fs3001_haptic_offset_calibration(fs3001);
	}
	if (!result)
		result = fs3001_haptic_get_lra_resistance(fs3001);
	if (switch_gain) {
		cleanup = fs3001_i2c_write(fs3001, FS3001_PGACTRL, gain);
		if (!cleanup)
			cleanup = fs3001_haptic_offset_calibration(fs3001);
		if (cleanup) {
			fs3001->offset = offset;
			fs3001->ram_init = 0;
		}
		if (!result)
			result = cleanup;
	}
	if (!result)
		result = sysfs_emit(buf, "%d\n", fs3001->lra);
out:
	mutex_unlock(&fs3001->lock);
	return result;
}

//show fs3001->gun_type(This parameter is not used at all in driver)
//cat gun_type
//0xff
static ssize_t fs3001_gun_type_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	pr_info("enter\n");

	return snprintf(buf, PAGE_SIZE, "0x%02x\n", fs3001->gun_type);
}

//set fs3001->gun_type
//cat gun_type
//0xff
//echo 254 > gun_type [hex is ok: echo 0xfe > gun_type]
//cat gun_type
//0xfe
static ssize_t fs3001_gun_type_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int val = 0;
	int rc = 0;
	pr_info("enter\n");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0)
		return rc;
	pr_info("value=%d\n", val);
	mutex_lock(&fs3001->lock);
	fs3001->gun_type = val;
	mutex_unlock(&fs3001->lock);
	return count;
}

//cat version
//v0.1.0.2
static ssize_t fs3001_version_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	pr_info("enter\n");

	return snprintf(buf, PAGE_SIZE, "%s\n", FOURSEMI_DRIVER_VERSION);
}

//show fs3001->bullet_nr(This parameter is not used at all in driver)
//cat bullet_nr
//0x00
static ssize_t fs3001_bullet_nr_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	pr_info("enter\n");

	return snprintf(buf, PAGE_SIZE, "0x%02x\n", fs3001->bullet_nr);
}

//set fs3001->bullet_nr
//cat bullet_nr
//0x00
//echo 1 > bullet_nr	[hex is ok]
//cat bullet_nr
//0x01
static ssize_t fs3001_bullet_nr_store(struct device *dev,
				      struct device_attribute *attr,
				      const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int val = 0;
	int rc = 0;
	pr_info("enter\n");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0)
		return rc;
	pr_info("value=%d\n", val);
	mutex_lock(&fs3001->lock);
	fs3001->bullet_nr = val;
	mutex_unlock(&fs3001->lock);
	return count;
}

//show fs3001->haptic_audio.ctr.cnt
//cat haptic_audio
//0
static ssize_t fs3001_haptic_audio_show(struct device *dev,
					struct device_attribute *attr,
					char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	ssize_t len = 0;
	pr_info("enter\n");

	if (READ_ONCE(fs3001->playback_error) < 0)
		return READ_ONCE(fs3001->playback_error);
	len += snprintf(buf + len, PAGE_SIZE - len, "%d\n",
			READ_ONCE(fs3001->haptic_audio.ctr.cnt));
	return len;
}

//it's for ram play
//CMD==0£ºnull
//CMD==1£ºplay
//CMD==255£ºstop

//echo 1 1 1 1 0
static ssize_t fs3001_haptic_audio_store(struct device *dev,
					 struct device_attribute *attr,
					 const char *buf, size_t count)
{
	struct fs3001 *fs = fs3001_from_dev(dev);
	unsigned int values[6];
	struct haptic_ctr command = { 0 };
	unsigned long flags;
	bool first = false;
	int result = 0;

	result = fs3001_parse_audio_command(buf, count, values);
	if (result)
		return result;
	mutex_lock(&fs->audio_control);
	if (fs->audio_stopping) {
		result = -EBUSY;
		goto out;
	}
	if (values[1] == FS3001_HAPTIC_CMD_STOP) {
		/* An audio stop cannot stop/relax another producer's active effect. */
		if (!READ_ONCE(fs->audio_active))
			goto out;
		/* Drop control while draining a worker that may be waiting for it;
		 * audio_stopping excludes every new command during that interval.
		 */
		spin_lock_irqsave(&fs->producer_lock, flags);
		fs->audio_stopping = true;
		fs->audio_active = false;
		spin_unlock_irqrestore(&fs->producer_lock, flags);
		mutex_unlock(&fs->audio_control);
		hrtimer_cancel(&fs->haptic_audio.timer);
		cancel_work_sync(&fs->haptic_audio.work);
		mutex_lock(&fs->audio_control);
		mutex_lock(&fs->haptic_audio.lock);
		fs3001_haptic_audio_ctr_list_clear(&fs->haptic_audio);
		fs->haptic_audio.ctr.cnt = 0;
		mutex_unlock(&fs->haptic_audio.lock);
		mutex_lock(&fs->lock);
		result = fs3001_haptic_audio_off(fs);
		WRITE_ONCE(fs->playback_error, result);
		mutex_unlock(&fs->lock);
		spin_lock_irqsave(&fs->producer_lock, flags);
		fs->audio_stopping = false;
		spin_unlock_irqrestore(&fs->producer_lock, flags);
		goto out;
	}
	spin_lock_irqsave(&fs->producer_lock, flags);
	if (READ_ONCE(fs->stopping))
		result = -ENODEV;
	else if (!READ_ONCE(fs->hapstream_stop_flag) || READ_ONCE(fs->osc_cali_run) ||
		 fs->state || fs->ff_pending || fs->ff_active_id >= 0)
		result = -EBUSY;
	else if (!READ_ONCE(fs->hardware_ready) || !READ_ONCE(fs->ram_init))
		result = -EAGAIN;
	else if (!fs->audio_active) {
		fs->audio_active = true;
		fs->playback_generation++;
		WRITE_ONCE(fs->rtp_irq_error, 0);
		first = true;
	}
	spin_unlock_irqrestore(&fs->producer_lock, flags);
	if (result)
		goto out;
	if (first) {
		hrtimer_cancel(&fs->timer);
		mutex_lock(&fs->lock);
		result = fs3001_haptic_stop(fs);
		if (!result)
			result = fs3001_haptic_audio_init(fs);
		if (!result) {
			pm_stay_awake(fs->dev);
			fs->wk_lock_flag = 1;
		} else
			fs3001_haptic_audio_off(fs);
		mutex_unlock(&fs->lock);
		if (result)
			goto out;
	}
	command.cnt = values[0];
	command.cmd = values[1];
	command.play = values[2];
	command.wavseq = values[3];
	command.loop = values[4];
	command.gain = values[5];
	mutex_lock(&fs->haptic_audio.lock);
	result = fs3001_haptic_audio_ctr_list_insert(&fs->haptic_audio, &command, fs->dev);
	mutex_unlock(&fs->haptic_audio.lock);
	if (result && first) {
		mutex_lock(&fs->lock);
		fs3001_haptic_audio_off(fs);
		mutex_unlock(&fs->lock);
	}
	if (!result) {
		WRITE_ONCE(fs->playback_error, 0);
		if (!hrtimer_active(&fs->haptic_audio.timer))
			hrtimer_start(&fs->haptic_audio.timer,
				ns_to_ktime((u64)fs->haptic_audio.delay_val * NSEC_PER_USEC), HRTIMER_MODE_REL);
	}
out:
	mutex_unlock(&fs->audio_control);
	return result ? result : count;
}

//show fs3001->dts_info.fs3001_bypass_system_gain
//cat bypass_system_gain
//bypass_system_gain = 0
static ssize_t fs3001_bypass_system_gain_show(struct device *dev,
					      struct device_attribute *attr,
					      char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	pr_info("enter\n");

	return snprintf(buf, PAGE_SIZE, "bypass_system_gain = %d\n",
			fs3001->dts_info.fs3001_bypass_system_gain);
}

//set fs3001->dts_info.fs3001_bypass_system_gain
//cat bypass_system_gain
//bypass_system_gain = 0
//echo 1 > bypass_system_gain
//cat bypass_system_gain
//bypass_system_gain = 1
static ssize_t fs3001_bypass_system_gain_store(struct device *dev,
					       struct device_attribute *attr,
					       const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int value;
	int result = fs3001_parse_hex_fields(buf, count, &value, 1, 1);

	if (result)
		return result;
	mutex_lock(&fs3001->lock);
	fs3001->dts_info.fs3001_bypass_system_gain = value;
	mutex_unlock(&fs3001->lock);
	return count;
}

//reset the chip
//echo 1 > reset
static ssize_t fs3001_reset_store(struct device *dev,
				  struct device_attribute *attr,
				  const char *buf, size_t count)
{
	struct fs3001 *fs = fs3001_from_dev(dev);
	unsigned long flags;
	unsigned int val = 0;
	int rc = 0;

	pr_info("enter");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0)
		return rc;

	if (val > 1)
		return -EINVAL;
	if (!val)
		return count;
	/* The published callback owns interface_lock and an idle atomic-producer
	 * claim. Do not cancel RAM work synchronously here: it may be waiting for
	 * this same interface lock. IRQs and already-published stop work are drained.
	 */
	if (fs->irq >= 0)
		disable_irq(fs->irq);
	hrtimer_cancel(&fs->timer);
	flush_work(&fs->long_vibrate_work);
	mutex_lock(&fs->lock);
	fs->hardware_ready = false;
	fs->ram_init = 0;
	fs->rtp_init = 0;
	fs->ram.len = 0;
	fs->ram_update_flag = -EAGAIN;
	fs->vib_stop_flag = false;
	rc = fs3001_haptic_stop(fs);
	if (!rc)
		rc = foursemi_haptic_softreset(dev_get_drvdata(dev));
	fs->init_error = 0;
	fs->initializing = true;
	mutex_unlock(&fs->lock);
	if (!rc) {
		fs3001_reg_init(fs);
		rc = fs->init_error;
	}
	if (!rc) {
		fs3001_f0_cali_setting_init(fs);
		rc = fs->init_error;
	}
	if (!rc)
		rc = fs3001_haptic_init(fs);
	if (!rc && fs->irq >= 0)
		rc = fs3001_interrupt_setup(fs);
	mutex_lock(&fs->lock);
	if (fs->init_error)
		rc = fs->init_error;
	fs->initializing = false;
	if (!rc && READ_ONCE(fs->stopping))
		rc = -ENODEV;
	if (rc)
		fs3001_haptic_stop(fs);
	else {
		fs->hardware_ready = true;
		fs->ram_load_attempts = 0;
	}
	spin_lock_irqsave(&fs->producer_lock, flags);
	fs->playback_generation++;
	fs->state = 0;
	fs->ff_pending = false;
	fs->ff_active_id = -1;
	fs->playback_error = rc;
	fs->rtp_irq_error = 0;
	spin_unlock_irqrestore(&fs->producer_lock, flags);
	mutex_unlock(&fs->lock);
	if (fs->irq >= 0)
		enable_irq(fs->irq);
	return rc ? rc : count;
}

static ssize_t fs3001_debug_enable_show(struct device *dev,
					struct device_attribute *attr,
					char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	ssize_t len = 0;
	pr_info("enter\n");

	len += snprintf(buf + len, PAGE_SIZE - len, "debug_enable = 0x%02X\n",
			fs3001->fs3001_debug_enable);
	return len;
}

static ssize_t fs3001_debug_enable_store(struct device *dev,
					 struct device_attribute *attr,
					 const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int value;
	int result = fs3001_parse_hex_fields(buf, count, &value, 1, 1);

	if (result)
		return result;
	WRITE_ONCE(fs3001->fs3001_debug_enable, value);
	return count;
}

static ssize_t fs3001_effect_id_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	ssize_t len = 0;
	pr_info("enter\n");

	len += snprintf(buf + len, PAGE_SIZE - len, "effect_id = 0x%02X\n",
			fs3001->effect_id);
	return len;
}

static ssize_t fs3001_effect_id_store(struct device *dev,
				      struct device_attribute *attr,
				      const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int value;
	int result = fs3001_parse_hex_fields(buf, count, &value, 1, 127);

	if (result)
		return result;
	mutex_lock(&fs3001->lock);
	fs3001->effect_id = value;
	mutex_unlock(&fs3001->lock);

	return count;
}

static ssize_t fs3001_buf_size_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	ssize_t len = 0;
	pr_info("enter\n");

	len += snprintf(buf + len, PAGE_SIZE - len, "buf_size = %d\n",
			fs3001->buf_size);
	return len;
}

static ssize_t fs3001_buf_size_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int val = 0;
	int rc = 0;

	pr_info("enter\n");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0) {
		pr_err("%s:input value out of range\n", FSERROR);
		return rc;
	}

	if (!val || val > U16_MAX - 1)
		return -ERANGE;
	mutex_lock(&fs3001->lock);
	fs3001->buf_size = val;
	mutex_unlock(&fs3001->lock);
	pr_info("buf_size = %d\n", fs3001->buf_size);

	return count;
}

static ssize_t fs3001_Qos_time_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	ssize_t len = 0;
	pr_info("enter\n");

	len += snprintf(buf + len, PAGE_SIZE - len, "Qos_time = %d\n",
			fs3001->Qos_time);
	return len;
}

static ssize_t fs3001_Qos_time_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int val = 0;
	int rc = 0;

	pr_info("enter\n");

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0) {
		pr_err("%s:input value out of range\n", FSERROR);
		return rc;
	}

	if (val > S32_MAX)
		return -ERANGE;
	mutex_lock(&fs3001->qos_lock);
	fs3001->Qos_time = val;
	mutex_unlock(&fs3001->qos_lock);
	pr_info("Qos_time = %d\n", fs3001->Qos_time);

	return count;
}

static ssize_t fs3001_auto_brake_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	ssize_t len = 0;
	pr_info("enter\n");

	len += snprintf(buf + len, PAGE_SIZE - len, "auto_brake = 0x%02X\n",
			fs3001->dts_info.fs3001_auto_brake);
	return len;
}

static ssize_t fs3001_auto_brake_store(struct device *dev,
				       struct device_attribute *attr,
				       const char *buf, size_t count)
{
	struct fs3001 *fs3001 = fs3001_from_dev(dev);
	unsigned int value;
	int result = fs3001_parse_hex_fields(buf, count, &value, 1, 1);

	if (result)
		return result;
	mutex_lock(&fs3001->lock);
	fs3001->dts_info.fs3001_auto_brake = value;
	mutex_unlock(&fs3001->lock);

	return count;
}

static FS3001_CONTROL_ATTR(f0, 0644, fs3001_f0_show, NULL, true);
static FS3001_CONTROL_ATTR(f0_ref, 0644, fs3001_f0_ref_show, fs3001_f0_ref_store, true);
static FS3001_DEVICE_ATTR(cont, 0644, fs3001_cont_show, fs3001_cont_store);
static FS3001_CONTROL_ATTR(register, 0644, fs3001_reg_show, fs3001_reg_store, true);
static FS3001_CONTROL_ATTR(registers, 0644, NULL, fs3001_regs_store, true);
static FS3001_DEVICE_ATTR(duration, 0644, fs3001_duration_show, fs3001_duration_store);
static FS3001_CONTROL_ATTR(index, 0644, fs3001_index_show, fs3001_index_store, true);
static FS3001_DEVICE_ATTR(activate, 0644, fs3001_activate_show, fs3001_activate_store);
static FS3001_DEVICE_ATTR(activate_mode, 0644, fs3001_activate_mode_show,
		   fs3001_activate_mode_store);
static FS3001_DEVICE_ATTR(state, 0644, fs3001_state_show, fs3001_state_store);
static FS3001_CONTROL_ATTR(seq, 0644, fs3001_seq_show, fs3001_seq_store, true);
static FS3001_CONTROL_ATTR(loop, 0644, fs3001_loop_show, fs3001_loop_store, true);
static FS3001_DEVICE_ATTR(rtp, 0644, fs3001_rtp_show, fs3001_rtp_store);
static FS3001_DEVICE_ATTR(sram_size, 0644, fs3001_sram_size_show, NULL);
static FS3001_CONTROL_ATTR(osc_cali, 0644, NULL, fs3001_osc_cali_store, true);
static FS3001_CONTROL_ATTR(gain, 0644, fs3001_gain_show, fs3001_gain_store, false);
static FS3001_CONTROL_ATTR(ram_update, 0644, fs3001_ram_update_show,
		   fs3001_ram_update_store, true);
static FS3001_DEVICE_ATTR(f0_save, 0644, fs3001_f0_save_show, fs3001_f0_save_store);
static FS3001_DEVICE_ATTR(osc_save, 0644, fs3001_osc_save_show, fs3001_osc_save_store);
static FS3001_DEVICE_ATTR(vbat_mode, 0644, fs3001_vbat_mode_show,
		   fs3001_vbat_mode_store);
static FS3001_CONTROL_ATTR(cali, 0644, fs3001_cali_show, fs3001_cali_store, true);
static FS3001_DEVICE_ATTR(cali_mode, 0644, fs3001_cali_mode_show,
		   fs3001_cali_mode_store);
static FS3001_CONTROL_ATTR(cont_drv_lvl, 0644, fs3001_cont_drv_lvl_show,
		   fs3001_cont_drv_lvl_store, true);
static FS3001_CONTROL_ATTR(cont_drv_time, 0644, fs3001_cont_drv_time_show,
		   fs3001_cont_drv_time_store, true);
static FS3001_CONTROL_ATTR(brk_times, 0644, fs3001_brk_times_show,
		   fs3001_brk_times_store, true);
static FS3001_DEVICE_ATTR(vbat_monitor, 0644, fs3001_vbat_monitor_show, NULL);
static FS3001_CONTROL_ATTR(lra_resistance, 0644, fs3001_lra_resistance_show, NULL, true);
static FS3001_DEVICE_ATTR(gun_type, 0644, fs3001_gun_type_show, fs3001_gun_type_store);
static FS3001_DEVICE_ATTR(bullet_nr, 0644, fs3001_bullet_nr_show,
		   fs3001_bullet_nr_store);
static FS3001_DEVICE_ATTR(haptic_audio, 0644, fs3001_haptic_audio_show,
		   fs3001_haptic_audio_store);
static FS3001_DEVICE_ATTR(bypass_system_gain, 0644, fs3001_bypass_system_gain_show,
		   fs3001_bypass_system_gain_store);
static FS3001_DEVICE_ATTR(version, 0644, fs3001_version_show, NULL);
static FS3001_DEVICE_ATTR(reg_inits, 0644, fs3001_reg_inits_show, NULL);
static FS3001_CONTROL_ATTR(reset, 0644, NULL, fs3001_reset_store, true);
static FS3001_DEVICE_ATTR(debug_enable, 0644, fs3001_debug_enable_show,
		   fs3001_debug_enable_store);
static FS3001_CONTROL_ATTR(effect_id, 0644, fs3001_effect_id_show,
		   fs3001_effect_id_store, true);
static FS3001_DEVICE_ATTR(buf_size, 0644, fs3001_buf_size_show, fs3001_buf_size_store);
static FS3001_DEVICE_ATTR(Qos_time, 0644, fs3001_Qos_time_show, fs3001_Qos_time_store);
static FS3001_DEVICE_ATTR(auto_brake, 0644, fs3001_auto_brake_show,
		   fs3001_auto_brake_store);

static struct attribute *fs3001_vibrator_attributes[] = {
	&fs_attr_state.attribute.attr,
	&fs_attr_duration.attribute.attr,
	&fs_attr_activate.attribute.attr,
	&fs_attr_activate_mode.attribute.attr,
	&fs_attr_index.attribute.attr,
	&fs_attr_gain.attribute.attr,
	&fs_attr_seq.attribute.attr,
	&fs_attr_loop.attribute.attr,
	&fs_attr_register.attribute.attr,
	&fs_attr_registers.attribute.attr,
	&fs_attr_rtp.attribute.attr,
	&fs_attr_ram_update.attribute.attr,
	&fs_attr_f0.attribute.attr,
	&fs_attr_f0_ref.attribute.attr,
	&fs_attr_cali.attribute.attr,
	&fs_attr_cali_mode.attribute.attr,
	&fs_attr_f0_save.attribute.attr,
	&fs_attr_osc_save.attribute.attr,
	&fs_attr_cont.attribute.attr,
	&fs_attr_cont_drv_lvl.attribute.attr,
	&fs_attr_cont_drv_time.attribute.attr,
	&fs_attr_brk_times.attribute.attr,
	&fs_attr_vbat_monitor.attribute.attr,
	&fs_attr_lra_resistance.attribute.attr,
	&fs_attr_sram_size.attribute.attr,
	&fs_attr_vbat_mode.attribute.attr,
	&fs_attr_osc_cali.attribute.attr,
	&fs_attr_gun_type.attribute.attr,
	&fs_attr_bullet_nr.attribute.attr,
	&fs_attr_haptic_audio.attribute.attr,
	&fs_attr_bypass_system_gain.attribute.attr,
	&fs_attr_version.attribute.attr,
	&fs_attr_reg_inits.attribute.attr,
	&fs_attr_reset.attribute.attr,
	&fs_attr_debug_enable.attribute.attr,
	&fs_attr_effect_id.attribute.attr,
	&fs_attr_buf_size.attribute.attr,
	&fs_attr_Qos_time.attribute.attr,
	&fs_attr_auto_brake.attribute.attr,
	NULL
};

struct attribute_group fs3001_vibrator_attribute_group = {
	.attrs = fs3001_vibrator_attributes
};

static int fs3001_haptic_play_effect_seq(struct fs3001 *fs3001,
					 unsigned char flag)
{
	unsigned int waveform;
	bool loop = fs3001->activate_mode == FS3001_HAPTIC_ACTIVATE_RAM_LOOP_MODE;
	int result;

	if (!flag)
		return fs3001_haptic_stop(fs3001);
	if (fs3001->effect_id < 0 || fs3001->effect_id > fs3001->dts_info.fs3001_rtp_id_boundary ||
	    (!loop && fs3001->activate_mode != FS3001_HAPTIC_ACTIVATE_RAM_MODE))
		return -EINVAL;
	waveform = loop ? fs3001->dts_info.fs3001_rtp_id_boundary + 1 :
		fs3001_ram_effect(fs3001->effect_id) + 1;
	if (waveform > 127)
		return -ERANGE;
#define EFFECT_STEP(operation) do { result = (operation); if (result) goto stop; } while (0)
	EFFECT_STEP(fs3001_haptic_set_wav_seq(fs3001, 0, waveform));
	EFFECT_STEP(fs3001_haptic_set_wav_seq(fs3001, 1, 0));
	EFFECT_STEP(fs3001_haptic_set_wav_loop(fs3001, 0, loop ? 15 : 0));
	EFFECT_STEP(fs3001_haptic_set_pwm(fs3001, fs3001->dts_info.fs3001_play_ram_srate));
	EFFECT_STEP(fs3001_haptic_play_mode(fs3001,
		loop ? FS3001_HAPTIC_RAM_LOOP_MODE : FS3001_HAPTIC_RAM_MODE));
	if (!fs3001->dts_info.fs3001_bypass_system_gain)
		EFFECT_STEP(fs3001_haptic_set_gain(fs3001, fs3001->level));
	EFFECT_STEP(fs3001_haptic_start(fs3001));
#undef EFFECT_STEP
	return 0;
stop:
	fs3001_haptic_stop(fs3001);
	return result;
}

static bool fs3001_arm_timer(struct fs3001 *fs, u32 generation)
{
	unsigned long flags;
	bool armed = false;

	spin_lock_irqsave(&fs->producer_lock, flags);
	if (!READ_ONCE(fs->stopping) && READ_ONCE(fs->hapstream_stop_flag) &&
	    generation == fs->playback_generation) {
		fs->timer_generation = generation;
		if (fs->duration)
			hrtimer_start(&fs->timer, ms_to_ktime(fs->duration), HRTIMER_MODE_REL);
		armed = true;
	}
	spin_unlock_irqrestore(&fs->producer_lock, flags);
	return armed;
}

static void fs3001_long_vibrate_work_routine(struct work_struct *work)
{
	struct fs3001 *fs3001 =
		container_of(work, struct fs3001, long_vibrate_work);
	u32 generation;
	unsigned long flags;
	bool enabled, led;
	int result, cleanup;

	mutex_lock(&fs3001->lock);
	generation = fs3001_apply_ff_request(fs3001, &enabled, &led);
	if (READ_ONCE(fs3001->stopping) || !READ_ONCE(fs3001->hapstream_stop_flag) ||
	    READ_ONCE(fs3001->audio_active) || READ_ONCE(fs3001->audio_stopping)) {
		mutex_unlock(&fs3001->lock);
		return;
	}
	hrtimer_cancel(&fs3001->timer);
	result = fs3001_haptic_stop(fs3001);
	if (fs3001->wk_lock_flag) {
		pm_relax(fs3001->dev);
		fs3001->wk_lock_flag = 0;
	}
	if (!result)
		result = READ_ONCE(fs3001->rtp_irq_error);
	if (result || !enabled)
		goto out;
	if (!fs3001->hardware_ready || !fs3001->ram_init) {
		result = -EAGAIN;
		goto out;
	}
	if (fs3001_rtp_cancelled(fs3001, generation)) {
		result = -ECANCELED;
		goto out;
	}
	if (fs3001->activate_mode == FS3001_HAPTIC_ACTIVATE_RTP_MODE) {
		result = fs3001_play_rtp_locked(fs3001, generation);
		goto out;
	}
	result = fs3001_haptic_upload_lra(fs3001, FS3001_F0_CALI);
	if (!result)
		result = fs3001_haptic_ram_vbat_compensate(fs3001,
			fs3001->activate_mode == FS3001_HAPTIC_ACTIVATE_RAM_LOOP_MODE);
	if (!result)
		result = led ? fs3001_haptic_play_wav_seq(fs3001, true) :
			fs3001->activate_mode == FS3001_HAPTIC_ACTIVATE_CONT_MODE ?
			fs3001_haptic_cont_config(fs3001) : fs3001_haptic_play_effect_seq(fs3001, true);
	if (!result && fs3001_rtp_cancelled(fs3001, generation))
		result = -ECANCELED;
	if (!result && (fs3001->activate_mode == FS3001_HAPTIC_ACTIVATE_RAM_LOOP_MODE ||
			fs3001->activate_mode == FS3001_HAPTIC_ACTIVATE_CONT_MODE)) {
		if (!fs3001_arm_timer(fs3001, generation))
			result = -ECANCELED;
		else {
			pm_stay_awake(fs3001->dev);
			fs3001->wk_lock_flag = 1;
		}
	}
out:
	if (result) {
		cleanup = fs3001_haptic_stop(fs3001);
		if (cleanup)
			fs3001->ram_init = 0;
	}
	spin_lock_irqsave(&fs3001->producer_lock, flags);
	if (generation == fs3001->playback_generation) {
		if (result || !enabled || fs3001->activate_mode == FS3001_HAPTIC_ACTIVATE_RTP_MODE) {
			fs3001->state = 0;
			fs3001->ff_active_id = -1;
		}
		WRITE_ONCE(fs3001->playback_error, result);
	}
	spin_unlock_irqrestore(&fs3001->producer_lock, flags);
	mutex_unlock(&fs3001->lock);
	wake_up_all(&fs3001->stop_wait_q);
}

static int fs3001_stream_hw_stop(struct fs3001 *fs)
{
	int result = fs3001_haptic_raminit(fs, false);
	int ret = fs3001_haptic_stop(fs);

	if (!result)
		result = ret;
	ret = fs3001_i2c_write_bits_1(fs, FS3001_INTMASK2, 1, 0, 0);
	if (!result)
		result = ret;
	ret = fs3001_haptic_enable_key(fs, false);
	if (!result)
		result = ret;
	if (result)
		fs->ram_init = 0;
	return result;
}

static int fs3001_stream_hw_prepare(struct fs3001 *fs)
{
	int result;

	atomic_set(&fs->exit_in_rtp_loop, 1);
	hrtimer_cancel(&fs->timer);
	hrtimer_cancel(&fs->haptic_audio.timer);
	cancel_work_sync(&fs->long_vibrate_work);
	cancel_work_sync(&fs->set_gain_work);
	cancel_work_sync(&fs->haptic_audio.work);
	if (fs->irq >= 0)
		synchronize_irq(fs->irq);
	mutex_lock(&fs->lock);
	mutex_lock(&fs->rtp_lock);
	result = fs3001_stream_hw_stop(fs);
	fs->rtp_init = 0;
	if (fs->wk_lock_flag) {
		pm_relax(fs->dev);
		fs->wk_lock_flag = 0;
	}
	spin_lock_irq(&fs->producer_lock);
	fs->audio_active = false;
	fs->state = 0;
	fs->ff_pending = false;
	fs->ff_active_id = -1;
	fs->playback_generation++;
	spin_unlock_irq(&fs->producer_lock);
	mutex_unlock(&fs->rtp_lock);
	mutex_unlock(&fs->lock);
	mutex_lock(&fs->haptic_audio.lock);
	fs3001_haptic_audio_ctr_list_clear(&fs->haptic_audio);
	mutex_unlock(&fs->haptic_audio.lock);
	atomic_set(&fs->exit_in_rtp_loop, 0);
	wake_up_all(&fs->stop_wait_q);
	return result;
}

static int fs3001_stream_hw_start(struct fs3001 *fs)
{
	int result = fs3001_haptic_play_mode(fs, FS3001_HAPTIC_RTP_MODE);

	if (!result)
		result = fs3001_haptic_play_go(fs);
	if (!result)
		result = fs3001_haptic_raminit(fs, true);
	return result;
}

static int fs3001_stream_hw_poll(struct fs3001 *fs, bool *running, bool *writable)
{
	u8 status, control, fifo;
	int result;

	result = fs3001_i2c_read(fs, FS3001_STATUS, &status);
	if (result < 0)
		return result;
	result = fs3001_i2c_read(fs, FS3001_SYSCTRL, &control);
	if (result < 0)
		return result;
	result = fs3001_i2c_read(fs, FS3001_INTSTATR2, &fifo);
	if (result < 0)
		return result;
	*running = (status & 1) || (control & 3) == 1;
	*writable = fifo & FS3001_INTSTAT2_MASK_B1_AE;
	return 0;
}

static int fs3001_stream_hw_write(struct fs3001 *fs, const u8 *data, size_t count)
{
	/* The bounded bulk helper already normalizes an exact transfer to zero. */
	return fs3001_i2c_writes(fs, FS3001_RTPWDATA, data, count);
}

static const struct fs3001_stream_ops fs3001_stream_hardware = {
	.prepare = fs3001_stream_hw_prepare, .start = fs3001_stream_hw_start,
	.poll = fs3001_stream_hw_poll, .write = fs3001_stream_hw_write,
	.stop = fs3001_stream_hw_stop,
};

//irq
//1:register as led driver
//2:init fs3001->timer(hrtimer_init)
//3:init work,wait_queue_head_t
int fs3001_vibrator_register(struct fs3001 *fs3001)
{
	int ret = 0;

	pr_info("enter\n");

#ifdef TIMED_OUTPUT
	pr_info("TIMED_OUT FRAMEWORK!\n");
	fs3001->vib_dev.name = "foursemi_vibrator";
	fs3001->vib_dev.get_time = fs3001_vibrator_get_time;
	fs3001->vib_dev.enable = fs3001_vibrator_enable;

	ret = sysfs_create_group(&fs3001->dev->kobj,
				 &fs3001_vibrator_attribute_group);
	if (ret < 0) {
		pr_err("%s:error creating bus sysfs attr files\n", FSERROR);
		return ret;
	}
	fs3001->sysfs_registered = true;

	ret = timed_output_dev_register(&(fs3001->vib_dev));
	if (ret < 0) {
		pr_err("%s:fail to create timed output dev\n", FSERROR);
		return ret;
	}
	fs3001->led_registered = true;

#else
	pr_info("loaded in leds_cdev framework!\n");
	fs3001->vib_dev.name = "foursemi_vibrator";
	fs3001->vib_dev.brightness_get = fs3001_haptic_brightness_get;
	fs3001->vib_dev.brightness_set_blocking = fs3001_haptic_brightness_set;

	ret = sysfs_create_group(&fs3001->dev->kobj,
				 &fs3001_vibrator_attribute_group);
	if (ret < 0) {
		pr_err("%s:error creating bus sysfs attr files\n", FSERROR);
		return ret;
	}
	fs3001->sysfs_registered = true;

	ret = led_classdev_register(fs3001->dev, &fs3001->vib_dev);
	if (ret < 0) {
		pr_err("%s:fail to create led dev\n", FSERROR);
		return ret;
	}
	fs3001->led_registered = true;

	ret = sysfs_create_link(&fs3001->vib_dev.dev->kobj,
				&fs3001->dev->kobj, "vibrator");
	if (ret < 0) {
		pr_err("%s:error creating class sysfs link attr files\n",
		       FSERROR);
		return ret;
	}
#endif

	return fs3001_stream_register(fs3001, &fs3001_stream_hardware);
}

void fs3001_vibrator_unregister(struct fs3001 *fs3001)
{
	fs3001_stream_unregister(fs3001);
	/* sysfs removal waits for active callbacks before their driver data dies. */
	if (fs3001->sysfs_registered) {
		sysfs_remove_group(&fs3001->dev->kobj,
				   &fs3001_vibrator_attribute_group);
		fs3001->sysfs_registered = false;
	}
	if (fs3001->led_registered) {
#ifdef TIMED_OUTPUT
		timed_output_dev_unregister(&fs3001->vib_dev);
#else
		sysfs_remove_link(&fs3001->vib_dev.dev->kobj, "vibrator");
		led_classdev_unregister(&fs3001->vib_dev);
#endif
		fs3001->led_registered = false;
	}
}

static void fs3001_haptic_misc_para_init(struct fs3001 *fs3001)
{
	pr_info("enter\n");

	//	set Waveform select to be square
	fs3001_i2c_write(fs3001, FS3001_BWAVCTRL, FS3001_BWAVCTRL_B1_0_SQUARE);
}

static void fs3001_hack_init(struct fs3001 *fs3001)
{
	pr_info("enter\n");
	fs3001_i2c_write(fs3001, FS3001_HDCTRL, 0xB1); //for short

	if (fs3001->name == FS3001_A1) {
		fs3001_haptic_enable_key(fs3001, true); //enable key
		fs3001_i2c_write_bits_1(
			fs3001, FS3001_ANACTRL, 1, 6,
			6); //Just in case of special circumstances, so enable it
		fs3001_i2c_write(fs3001, FS3001_OTPPG0W2B4,
				 0x00); //for A1 short
		fs3001_i2c_write_bits_1(fs3001, FS3001_ANACTRL, 0, 6, 6);
		fs3001_haptic_enable_key(fs3001, false); //disable key
	}
}

/* zzzz
static void fs3001_haptic_duration_ram_play_config(struct fs3001 *fs3001,int duration)
{
	unsigned char seq = 0;
	unsigned char loop = 0;

	pr_info( "enter %d\n",duration);

	if(duration == 200)
	{
		duration = 100;//wrong
	}

	if(duration == 12)
	{
		duration = 0;//ring
	}

	if(duration == 65 || duration == 95)
	{
		seq = 1;//short-strong
		loop = 0;
	}
	else if((duration < fs3001->dts_info.fs3001_duration_time[0]) && duration != 12)
	{
		seq = 3;//0-30 short-weak
		loop = 0;
	}
	else if((duration >= fs3001->dts_info.fs3001_duration_time[0]) && (duration < fs3001->dts_info.fs3001_duration_time[1]))
	{
		seq = 1;//30-60 short-strong
		loop = 0;
	}
	else if((duration >= fs3001->dts_info.fs3001_duration_time[1]) && (duration < fs3001->dts_info.fs3001_duration_time[2]) && duration != 65)
	{
		seq = 5;//60-90 long-weak
		loop = 15;
	}
	else if((duration >= fs3001->dts_info.fs3001_duration_time[2]) && duration != 95)
	{
		seq = 4;//over 90 long-strong
		loop = 15;
	}
	else
	{
		seq = 0;
		loop = 0;
	}

	fs3001_haptic_set_wav_seq(fs3001,0,seq);
	fs3001_haptic_set_wav_loop(fs3001,0,loop);
	fs3001_haptic_set_wav_seq(fs3001,1,0);
	fs3001_haptic_set_wav_loop(fs3001,1,0);
}
*/

static int fs3001_haptic_diagnostic_sequence(struct fs3001 *fs,
					   struct fs3001_diagnostic_state *saved)
{
	int result;

#define DIAG_STEP(operation) do { result = (operation); if (result) return result; } while (0)
	/* Keep the actual IRQ/trigger routing and analog configuration, including
	 * on a no-IRQ board, rather than imposing hard-coded defaults afterwards.
	 */
	DIAG_STEP(fs3001_i2c_read(fs, FS3001_INTCTRL, &saved->interrupt));
	DIAG_STEP(fs3001_i2c_read(fs, FS3001_ANACTRL, &saved->analog));
	DIAG_STEP(fs3001_i2c_read(fs, FS3001_SWDIAG1, &saved->software));
	DIAG_STEP(fs3001_i2c_read(fs, FS3001_SARCTRL, &saved->sar));
	saved->valid = true;
	DIAG_STEP(fs3001_haptic_enable_key(fs, true));
	DIAG_STEP(fs3001_i2c_write_bits_1(fs, FS3001_INTCTRL, 0, 7, 7));
	DIAG_STEP(fs3001_i2c_write(fs, FS3001_ANACTRL, 0x40));
	DIAG_STEP(fs3001_i2c_write(fs, FS3001_SWDIAG1, 0xc0));
	usleep_range(1000, 2000);
	DIAG_STEP(fs3001_i2c_write(fs, FS3001_SWDIAG1, 0xd2));
	usleep_range(1000, 2000);
#undef DIAG_STEP
	return 0;
}

static int fs3001_haptic_diagnostic_restore(struct fs3001 *fs,
					  const struct fs3001_diagnostic_state *saved)
{
	int result = 0, ret;

	if (!saved->valid)
		return 0;
#define DIAG_RESTORE(operation) do { ret = (operation); if (!result) result = ret; } while (0)
	DIAG_RESTORE(fs3001_i2c_write(fs, FS3001_SWDIAG1, saved->software));
	DIAG_RESTORE(fs3001_i2c_write(fs, FS3001_SARCTRL, saved->sar));
	DIAG_RESTORE(fs3001_i2c_write(fs, FS3001_ANACTRL, saved->analog));
	DIAG_RESTORE(fs3001_i2c_write(fs, FS3001_INTCTRL, saved->interrupt));
	DIAG_RESTORE(fs3001_haptic_enable_key(fs, false));
#undef DIAG_RESTORE
	if (result)
		fs->ram_init = 0;
	return result;
}

static int fs3001_haptic_sar_sample(struct fs3001 *fs, u8 capture, unsigned int *sample)
{
	u8 low, high;
	int result = fs3001_i2c_write(fs, FS3001_SARCTRL, capture);

	if (result)
		return result;
	usleep_range(1000, 2000);
	result = fs3001_i2c_read(fs, FS3001_SARTS_L, &low);
	if (!result)
		result = fs3001_i2c_read(fs, FS3001_SARTS_L, &low);
	if (!result)
		result = fs3001_i2c_read(fs, FS3001_SARTS_H, &high);
	if (!result)
		*sample = (high & 3) * 256U + low;
	return result;
}

static int fs3001_haptic_offset_calibration(struct fs3001 *fs)
{
	struct fs3001_diagnostic_state saved = { 0 };
	unsigned int sample, total = 0, offset = 0, i;
	u8 previous_low = 0, previous_high = 0;
	bool written = false;
	int result, cleanup;

	result = fs3001_haptic_diagnostic_sequence(fs, &saved);
	if (result)
		goto restore;
	for (i = 0x92; i <= 0x93; i++) {
		result = fs3001_haptic_sar_sample(fs, i, &sample);
		if (!result && (sample < 100 || sample > 350))
			result = -ERANGE;
		if (result)
			goto restore;
	}
	result = fs3001_i2c_write(fs, FS3001_SWDIAG1, 0xde);
	if (result)
		goto restore;
	usleep_range(1000, 2000);
	for (i = 0; i < FS3001_OFFSET_RETRIES; i++) {
		result = fs3001_haptic_sar_sample(fs, 0x90, &sample);
		if (result)
			goto restore;
		total += sample;
	}
	offset = total / FS3001_OFFSET_RETRIES;
	if (offset < 506 || offset > 518) {
		result = -ERANGE;
		goto restore;
	}
	result = fs3001_i2c_read(fs, FS3001_DIAGLRA_L, &previous_low);
	if (!result)
		result = fs3001_i2c_read(fs, FS3001_DIAGLRA_H, &previous_high);
	if (result)
		goto restore;
	written = true;
	result = fs3001_i2c_write(fs, FS3001_DIAGLRA_L, offset & 255);
	if (!result)
		result = fs3001_i2c_write_bits_1(fs, FS3001_DIAGLRA_H, offset >> 8, 1, 0);
restore:
	if (result && written) {
		/* Even a failed bus write may have been partly delivered. */
		cleanup = fs3001_i2c_write(fs, FS3001_DIAGLRA_L, previous_low);
		if (fs3001_i2c_write(fs, FS3001_DIAGLRA_H, previous_high) || cleanup)
			fs->ram_init = 0;
	}
	cleanup = fs3001_haptic_diagnostic_restore(fs, &saved);
	if (!result)
		result = cleanup;
	if (!result)
		fs->offset = offset;
	return result;
}

static void fs3001_ram_work_routine(struct work_struct *work)
{
	struct fs3001 *fs3001 =
		container_of(work, struct fs3001, ram_work.work);
	int result = -EBUSY;

	pr_info("enter\n");
	down_write(&fs3001->interface_lock);
	if (!READ_ONCE(fs3001->stopping) && READ_ONCE(fs3001->hapstream_stop_flag) &&
	    !READ_ONCE(fs3001->audio_active) && !READ_ONCE(fs3001->audio_stopping)) {
		result = fs3001_control_claim(fs3001, &fs_attr_ram_update);
		if (!result) {
			fs3001_ram_update(fs3001);
			fs3001_control_release(fs3001, &fs_attr_ram_update);
		}
	}
	if (result == -EBUSY && !READ_ONCE(fs3001->stopping) && fs3001->ram_load_attempts < 20) {
		fs3001->ram_load_attempts++;
		schedule_delayed_work(&fs3001->ram_work, msecs_to_jiffies(1000));
	}
	up_write(&fs3001->interface_lock);
}

int fs3001_ram_work_init(struct fs3001 *fs3001)
{
	int ram_timer_val = 8000;

	pr_info("enter\n");
	INIT_DELAYED_WORK(&fs3001->ram_work, fs3001_ram_work_routine);
	WRITE_ONCE(fs3001->ram_work_ready, true);
	schedule_delayed_work(&fs3001->ram_work,
			      msecs_to_jiffies(ram_timer_val));
	return 0;
}

static enum hrtimer_restart
fs3001_haptic_audio_timer_func(struct hrtimer *timer)
{
	struct fs3001 *fs3001 =
		container_of(timer, struct fs3001, haptic_audio.timer);

	if (READ_ONCE(fs3001->stopping) || !READ_ONCE(fs3001->hapstream_stop_flag) ||
	    !READ_ONCE(fs3001->audio_active) || READ_ONCE(fs3001->audio_stopping))
		return HRTIMER_NORESTART;
	queue_work(fs3001->work_queue, &fs3001->haptic_audio.work);

	hrtimer_forward_now(timer,
		ktime_set(fs3001->haptic_audio.timer_val / 1000000,
			  (fs3001->haptic_audio.timer_val % 1000000) * 1000));
	return HRTIMER_RESTART;
}

int fs3001_vibrator_init(struct fs3001 *fs3001)
{
	/* All IRQ/FF/LED/work callbacks see completely initialized state. */
	mutex_init(&fs3001->lock);
	mutex_init(&fs3001->rtp_lock);
	mutex_init(&fs3001->audio_control);
	mutex_init(&fs3001->qos_lock);
	mutex_init(&fs3001->haptic_audio.lock);
	init_rwsem(&fs3001->interface_lock);
	spin_lock_init(&fs3001->producer_lock);
	init_waitqueue_head(&fs3001->wait_q);
	init_waitqueue_head(&fs3001->stop_wait_q);
	atomic_set(&fs3001->is_in_rtp_loop, 0);
	atomic_set(&fs3001->exit_in_rtp_loop, 0);
	hrtimer_init(&fs3001->timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	fs3001->timer.function = fs3001_vibrator_timer_func;
	fs3001->haptic_audio.delay_val = 1;
	fs3001->haptic_audio.timer_val = 21318;
	INIT_LIST_HEAD(&fs3001->haptic_audio.ctr_list);
	hrtimer_init(&fs3001->haptic_audio.timer, CLOCK_MONOTONIC,
		     HRTIMER_MODE_REL);
	fs3001->haptic_audio.timer.function = fs3001_haptic_audio_timer_func;
	INIT_WORK(&fs3001->haptic_audio.work, fs3001_haptic_audio_work_routine);
	INIT_WORK(&fs3001->long_vibrate_work, fs3001_long_vibrate_work_routine);
	INIT_WORK(&fs3001->set_gain_work, fs3001_haptics_set_gain_work_routine);
	fs3001->gun_type = 0xff;
	fs3001->irq = -1;
	fs3001->runtime_ready = true;
	fs3001->hapstream_stop_flag = true;
	fs3001->work_queue = alloc_ordered_workqueue("fs3001_vibrator", WQ_MEM_RECLAIM);
	return fs3001->work_queue ? 0 : -ENOMEM;
}

/* Called only after IRQ, input, LED and sysfs producers have been withdrawn. */
void fs3001_vibrator_cleanup(struct fs3001 *fs3001)
{
	if (!fs3001->runtime_ready)
		return;
	WRITE_ONCE(fs3001->stopping, true);
	WRITE_ONCE(fs3001->hardware_ready, false);
	atomic_set(&fs3001->exit_in_rtp_loop, 1);
	wake_up_all(&fs3001->wait_q);
	wake_up_all(&fs3001->stop_wait_q);
	if (fs3001->ram_work_ready)
		cancel_delayed_work_sync(&fs3001->ram_work);
	hrtimer_cancel(&fs3001->haptic_audio.timer);
	hrtimer_cancel(&fs3001->timer);
	cancel_work_sync(&fs3001->haptic_audio.work);
	cancel_work_sync(&fs3001->long_vibrate_work);
	cancel_work_sync(&fs3001->set_gain_work);
	if (fs3001->work_queue) {
		destroy_workqueue(fs3001->work_queue);
		fs3001->work_queue = NULL;
	}
	/* A running worker may have armed a timer before observing stopping. */
	hrtimer_cancel(&fs3001->timer);
	fs3001_haptic_audio_ctr_list_clear(&fs3001->haptic_audio);
	if (fs3001_haptic_stop(fs3001))
		dev_warn(fs3001->dev, "failed to stop haptic during teardown\n");
	vfree(fs3001->rtp_container);
	fs3001->rtp_container = NULL;
	mutex_lock(&fs3001->qos_lock);
	if (cpu_latency_qos_request_active(&fs3001->qos_request))
		cpu_latency_qos_remove_request(&fs3001->qos_request);
	fs3001->qos_users = 0;
	mutex_unlock(&fs3001->qos_lock);
	if (fs3001->wk_lock_flag) {
		pm_relax(fs3001->dev);
		fs3001->wk_lock_flag = 0;
	}
	if (fs3001->wakeup_enabled) {
		device_init_wakeup(fs3001->dev, false);
		fs3001->wakeup_enabled = false;
	}
	fs3001->audio_active = false;
	fs3001->audio_stopping = false;
	fs3001->runtime_ready = false;
}

static void fs3001_haptic_auto_brk_enable(struct fs3001 *fs3001,
					  unsigned int flag)
{
	pr_info("enter, flag = %d\n", flag);

	fs3001_i2c_write_bits_1(fs3001, FS3001_BRKCTRL, (unsigned char)flag, 7,
				7);
}

void fs3001_reg_init(struct fs3001 *fs3001)
{
	int i = 0;
	unsigned char uc_reg_addr = 0, uc_reg_val = 0, uc_start = 0, uc_end = 0;
	//0x927000 fs3001_i2c_write_bits_1(fs3001, 0x92,00,7,0);
	//0x934003 fs3001_i2c_write_bits_1(fs3001, 0x93,3,4,0);

	pr_info("enter\n");

	mutex_lock(&fs3001->lock);
	for (i = 0; i < ARRAY_SIZE(fs3001->dts_info.fs3001_reg_inits); i++) {
		if (fs3001->dts_info.fs3001_reg_inits[i] != 0xffffff) {
			uc_reg_addr =
				(fs3001->dts_info.fs3001_reg_inits[i] >> 16) &
				0xff;
			uc_reg_val =
				fs3001->dts_info.fs3001_reg_inits[i] & 0xff;
			uc_end = (fs3001->dts_info.fs3001_reg_inits[i] >> 8) &
				 0xf;
			uc_start =
				((fs3001->dts_info.fs3001_reg_inits[i] >> 12) &
				 0xf) +
				uc_end;

			fs3001_i2c_write_bits_1(fs3001, uc_reg_addr, uc_reg_val,
						uc_start, uc_end);
		}
	}
	mutex_unlock(&fs3001->lock);
}

void fs3001_f0_cali_setting_init(struct fs3001 *fs3001)
{
	pr_info("enter\n");

	mutex_lock(&fs3001->lock);

	fs3001_haptic_set_f0_ref(fs3001);
	//	DRV1_lvl
	fs3001_i2c_write(fs3001, FS3001_DRVCFG1,
			 fs3001->dts_info.fs3001_cont_drv1_lvl);
	//	DRV2_lvl
	fs3001_i2c_write(fs3001, FS3001_DRVCFG2,
			 fs3001->dts_info.fs3001_cont_drv2_lvl);
	//  DRV1_TIME
	fs3001_i2c_write(fs3001, FS3001_DRVCFG3,
			 fs3001->dts_info.fs3001_cont_drv1_time);
	//  DRV2_TIME
	fs3001_i2c_write(fs3001, FS3001_DRVCFG4,
			 fs3001->dts_info.fs3001_cont_drv2_time);
	//  cont_1_period
	fs3001_i2c_write(fs3001, FS3001_TRKCFG2,
			 fs3001->dts_info.fs3001_cont_1_period & 0xff);
	fs3001_i2c_write_bits_1(fs3001, FS3001_TRKCFG3,
				fs3001->dts_info.fs3001_cont_1_period >> 8, 4,
				0);
	//	brk_slopeth
	fs3001_i2c_write(fs3001, FS3001_BRKCFG1,
			 fs3001->dts_info.fs3001_brk_slopeth & 0xff);
	//	brk_gain
	fs3001_i2c_write(fs3001, FS3001_BRKCFG4,
			 fs3001->dts_info.fs3001_brk_gain & 0xff);
	//	brk_times
	fs3001_i2c_write_bits_1(fs3001, FS3001_BRKCFG5,
				fs3001->dts_info.fs3001_brk_times, 4, 0);
	//	brk_noise_gate
	fs3001_i2c_write(fs3001, FS3001_BEMFDCFG4,
			 fs3001->dts_info.fs3001_brk_noise_gate & 0xff);
	//	brk_1_period
	fs3001_i2c_write(fs3001, FS3001_TRKCFG6,
			 fs3001->dts_info.fs3001_brk_1_period & 0xff);
	fs3001_i2c_write_bits_1(fs3001, FS3001_TRKCFG7,
				fs3001->dts_info.fs3001_brk_1_period >> 8, 4,
				0);
	//	brk_pgagain
	fs3001_haptic_set_pgagain(fs3001, fs3001->dts_info.fs3001_brk_pgagain);
	//	brk_margin
	fs3001_i2c_write(fs3001, FS3001_TRKCFG4,
			 fs3001->dts_info.fs3001_brk_margin & 0xff);

	//fs3001_i2c_write_bits_1(fs3001, FS3001_FDETCTRL, fs3001->dts_info.fs3001_average_number,3,0);
	//fs3001_i2c_write(fs3001, FS3001_FDETCFG1, fs3001->dts_info.fs3001_try_number & 0xff);
	//fs3001_i2c_write(fs3001, FS3001_TRKCFG5, fs3001->dts_info.fs3001_apt_step & 0xff);
	//fs3001_i2c_write(fs3001, FS3001_BEMFDCFG14, fs3001->dts_info.fs3001_zc_timeout_f0 & 0xff);
	//fs3001_i2c_write(fs3001, FS3001_BEMFDCFG9, fs3001->dts_info.fs3001_zc_timeout & 0xff);
	//fs3001_i2c_write(fs3001, FS3001_BEMFDCFG10, fs3001->dts_info.fs3001_tra_margin & 0xff);
	mutex_unlock(&fs3001->lock);
}

static int fs3001_read_boot_f0(const struct device_node *chosen, unsigned int *trim)
{
	struct property *property;
	int length;

	if (!chosen)
		return -ENODATA;
	property = of_find_property(chosen, "bootargs", &length);
	if (!property)
		return -ENODATA;
	if (!property->value || length <= 0)
		return -EINVAL;
	return fs3001_parse_boot_f0(property->value, length, trim);
}

static int fs3001_haptic_init_f0(struct fs3001 *fs3001,
				 const struct device_node *chosen)
{
	unsigned int trim;
	int result;

	switch (fs3001->dts_info.fs3001_f0_cali_data_mode) {
	case FS3001_F0_CALI_DATA_SELF_MODE:
		/* The pinned stock mode 0 does not calibrate during probe. */
		return 0;
	case FS3001_F0_CALI_DATA_CMDLINE_MODE:
		result = fs3001_read_boot_f0(chosen, &trim);
		if (result == -ENODATA)
			return fs3001_haptic_f0_calibration(fs3001);
		if (result)
			return result;
		fs3001->f0_cali_data = trim;
		return 0;
	case FS3001_F0_CALI_DATA_DTS_MODE:
		trim = fs3001->dts_info.fs3001_lk_f0_cali;
		if (trim > U8_MAX)
			return -ERANGE;
		if (trim)
			fs3001->f0_cali_data = trim;
		else
			dev_warn(fs3001->dev, "DT has no F0 trim; no probe-time fallback in mode 2\n");
		return 0;
	default:
		return -EINVAL;
	}
}

int fs3001_haptic_init(struct fs3001 *fs3001)
{
	struct device_node *chosen = NULL;
	int ret = 0;
	unsigned char i = 0;
	unsigned char reg_val = 0;

	pr_info("enter\n");
	mutex_lock(&fs3001->lock);
	//haptic init
	fs3001->fs3001_debug_enable = 0;
	fs3001->buf_size = 384;
	fs3001->Qos_time = 0;
	fs3001->osc_cali_data = 0x90;
	fs3001->activate_mode = fs3001->dts_info.fs3001_default_vib_mode;
	ret = fs3001_i2c_read(fs3001, FS3001_GAINCFG, &reg_val);
	fs3001->gain = reg_val;
	pr_info("fs3001->gain = 0x%02X\n", fs3001->gain);
	for (i = 0; i < FS3001_SEQUENCER_SIZE; i++) {
		reg_val =
			fs3001_i2c_read_bits(fs3001, FS3001_WFSCFG1 + i, 6, 0);
		fs3001->seq[i] = reg_val;
	}

	//FS3001_HAPTIC_STANDBY_MODE:just call fs3001_haptic_stop(fs3001);
	fs3001_haptic_play_mode(fs3001, FS3001_HAPTIC_STANDBY_MODE);

	fs3001_haptic_set_pwm(fs3001, fs3001->dts_info.fs3001_play_ram_srate);

	// misc value init: Write registers according to the Settings in DTS
	//1: cont setting
	//2: brake setting
	fs3001_haptic_misc_para_init(fs3001);

	fs3001_hack_init(fs3001);

	//set motor protect
	fs3001_haptic_swicth_motor_protect_config(fs3001, true);
	//Based on the IRQ-GPIO Settings in DTS, decide whether to turn TRIG on or not
	fs3001_haptic_trig_config(fs3001);

	//offset_calibration
	ret = fs3001_haptic_offset_calibration(fs3001);
	if (ret) {
		mutex_unlock(&fs3001->lock);
		return ret;
	}
	//config auto_brake
	fs3001_haptic_auto_brk_enable(fs3001,
				      fs3001->dts_info.fs3001_auto_brake);

	/* Only mode 1 consumes /chosen; keep its reference local to this probe. */
	if (fs3001->dts_info.fs3001_f0_cali_data_mode == FS3001_F0_CALI_DATA_CMDLINE_MODE)
		chosen = of_find_node_by_path("/chosen");
	ret = fs3001_haptic_init_f0(fs3001, chosen);
	of_node_put(chosen);

	mutex_unlock(&fs3001->lock);
	return ret;
}

int fs3001_interrupt_setup(struct fs3001 *fs3001)
{
	unsigned char reg_val = 0;
	int result;

	pr_info("enter\n");

	//INT clear 0xAC
	result = fs3001_i2c_read(fs3001, FS3001_INTSTAT1, &reg_val);
	if (result < 0)
		return result;
	pr_info("reg INTSTAT1=0x%02X\n", reg_val);
	//INT clear 0xAD
	result = fs3001_i2c_read(fs3001, FS3001_INTSTAT2, &reg_val);
	if (result < 0)
		return result;
	pr_info("reg INTSTAT2=0x%02X\n", reg_val);

	//INTM7	7	RW	1h	Interrupt source request mask - OC
	//INTM6	6	RW	1h	Interrupt source request mask - UV
	//INTM5	5	RW	1h	Interrupt source request mask - OV
	//INTM4	4	RW	1h	Interrupt source request mask - OTP
	//INTM3	3	RW	1h	Interrupt source request mask - DC
	//INTM2	2	RW	1h	Interrupt source request mask - VCM fault
	//INTM1	1	RW	1h	Interrupt source request mask - reserved
	//INTM0	0	RW	1h	Interrupt source request mask - a fault removal

	//Since ae and empty are always 1, if there is a non-sticky interrupt source,
	//then the interruption will occur all the time, and the default is that it is
	//sticky, so we need to read the above first to clear out ae and empty. The following
	//sentence opens all interrupt sources and marks them first, which is not useful,
	//because even if the interrupt is triggered, there is no special
	//processing (if the chip is not working properly, just read the status register).
	//xxxx 20220913: close all INT source
	//fs3001_i2c_write_bits_1(fs3001, FS3001_INTMASK1,0b00000010,7,0);//enable OC,UV,OV,OTP,DC,VCM, reserved,fault removal
	return 0;
}

irqreturn_t fs3001_irq(int irq, void *data)
{
	struct fs3001 *fs3001 = data;
	u8 faults, events;
	int result;

	if (READ_ONCE(fs3001->stopping))
		return IRQ_HANDLED;

	if (!READ_ONCE(fs3001->hapstream_stop_flag)) {
		return IRQ_HANDLED;
	}

	atomic_set(&fs3001->is_in_rtp_loop, 1);
	/* A single sleepable RTP owner supplies FIFO data, including on no-IRQ
	 * boards. The IRQ only acknowledges and reports hardware status; it never
	 * copies data from a shared/freed firmware buffer or takes rtp_lock.
	 */
	result = fs3001_i2c_read(fs3001, FS3001_INTSTAT1, &faults);
	if (result >= 0)
		result = fs3001_i2c_read(fs3001, FS3001_INTSTAT2, &events);
	if (result < 0 || faults & GENMASK(7, 2)) {
		WRITE_ONCE(fs3001->rtp_irq_error, result < 0 ? result : -EIO);
		if (!READ_ONCE(fs3001->rtp_routine_on)) {
			atomic_set(&fs3001->exit_in_rtp_loop, 1);
			queue_work(fs3001->work_queue, READ_ONCE(fs3001->audio_active) ?
				   &fs3001->haptic_audio.work : &fs3001->long_vibrate_work);
		}
	}
	atomic_set(&fs3001->is_in_rtp_loop, 0);
	wake_up_all(&fs3001->wait_q);

	return IRQ_HANDLED;
}

//fs3001_check_qualify
int fs3001_check_qualify(struct fs3001 *fs3001)
{
	unsigned char reg = 0;
	int ret = 0;

	pr_info("enter\n");

	ret = fs3001_i2c_read(fs3001, FS3001_CHIPINI, &reg);
	if (ret < 0) {
		pr_err("%s:failed to read register 0x0E: %d\n", FSERROR, ret);
		return ret;
	}
	if (util_get_bit(reg, 1) == 1) {
		return 1; //otped
	}
	pr_err("%s:register 0x0E error: 0x%02x\n", FSERROR, reg);
	return 0;
}

//fs3001_haptics_upload_effect
//1: case: fs3001->effect_type == FF_CONSTANT
//    fs3001->duration = effect->replay.length;
//    fs3001->activate_mode = FS3001_HAPTIC_ACTIVATE_RAM_LOOP_MODE;
//    fs3001->effect_id = fs3001->dts_info.fs3001_rtp_id_boundary;
//    In this case, the vibration can be played for a fixed duration. The duration is effect->replay.length. The mode is recorded as Ram loop, vibration mode, and fs3001_rtp_id_boundary (10 in DTS). How do you control the loop time? The essence is to use a timer, the time is up, the RAM play to stop.

//2£ºfs3001->effect_type == FF_PERIODIC
//    Custom_data stores the user-specified play information in this effect-> u.putiodic.custom_data. Use copy_from_user to store this information in the variable data[]
//    fs3001->effect_id = data[0]    //get effect_id
//     A£ºIf effect_id is between 0 and 9 (i.e., <boundary), then activate_mode is recorded as FS3001_HAPTIC_ACTIVATE_RAM_MODE
//     B£ºIf effect_id>=10, then activate_mode is recorded as FS3001_HAPTIC_ACTIVATE_RTP_MODE
//     C£ºBoth A and B need to save the duration for effect_id (obtained from DTS) to data[1], data[2]
//     Finally, use copy_to_user to return the data[] information to effect->u.periodic.custom_data
void fs3001_haptics_set_gain_work_routine(struct work_struct *work)
{
	char str[300];
	struct fs3001 *fs3001 =
		container_of(work, struct fs3001, set_gain_work);

	mutex_lock(&fs3001->lock);
	if (READ_ONCE(fs3001->stopping) || !READ_ONCE(fs3001->hapstream_stop_flag) ||
	    READ_ONCE(fs3001->audio_active) || READ_ONCE(fs3001->audio_stopping) ||
	    !READ_ONCE(fs3001->hardware_ready) || READ_ONCE(fs3001->control_active))
		goto out;

	sprintf(str, "%s, enter\n", __func__);
	fs3001_debug_message(fs3001, str);

	if (fs3001->new_gain >= 0x7FFF) {
		fs3001->level = 0x80; //128
	} else if (fs3001->new_gain <= 0x3FFF) {
		fs3001->level = 0x1E; //30
	} else {
		fs3001->level = (fs3001->new_gain - 16383) / 128;
	}

	if (fs3001->level < 0x1E) {
		fs3001->level = 0x1E; //30
	}

	sprintf(str, "%s, set_gain queue work, new_gain = %x level = %x \n",
		__func__, fs3001->new_gain, fs3001->level);
	fs3001_debug_message(fs3001, str);

	WRITE_ONCE(fs3001->playback_error, fs3001_haptic_set_gain(fs3001, fs3001->level));
out:
	mutex_unlock(&fs3001->lock);
}
