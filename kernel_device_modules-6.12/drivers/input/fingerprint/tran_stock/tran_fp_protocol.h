/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef X6833B_TRAN_FP_PROTOCOL_H
#define X6833B_TRAN_FP_PROTOCOL_H
#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/types.h>
#else
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
typedef uint8_t u8;
typedef uint32_t u32;
#endif

/* The supplied V908 module's REE identification commands, NOT image/authentication
 * or TEE commands. Unknown identities and transport errors never become matches.
 * In particular no byte swapping, vendor fallback or userspace-supplied name can
 * manufacture a detected sensor. See STOCK-PORTING.rst for exact evidence.
 */
enum tran_fp_vendor { TRAN_FP_GOODIX, TRAN_FP_CHIPONE, TRAN_FP_SILEAD, TRAN_FP_VENDORS };
struct tran_fp_identity { enum tran_fp_vendor vendor; const char *chip, *device, *name; };
struct tran_fp_transport {
	void *data;
	int (*reset)(void *data, u32 low_us, u32 high_us);
	int (*transfer)(void *data, const u8 *tx, u8 *rx, unsigned int bytes);
};

static inline int tran_fp_status(int ret) { return ret > 0 ? -EIO : ret; }
static inline const char *tran_fp_chip_name(enum tran_fp_vendor vendor, const u8 id[4])
{
	if (vendor == TRAN_FP_GOODIX) {
		if (id[0] == 0x12 && id[1] == 0x31) return "GW9578";
		if (id[0] == 0x12 && id[1] == 0x61) return "GW9598";
		if (id[0] == 0x12 && id[1] == 0x12) return "G6";
		if (id[0] == 0x05 && id[2] == 0x02 && id[3] == 0x01) {
			if (id[1] == 0x01) return "GF3636";
			if (id[1] == 0x02) return "GF3956";
			if (id[1] == 0x03) return "GF3976";
		}
	} else if (vendor == TRAN_FP_CHIPONE && id[1] == 0x73) {
		if (id[2] == 0x12) return "ICNF7312BL";
		if (id[2] == 0x32) return "ICNF7332AL";
		if (id[2] == 0x19) return "ICNF7319AL";
		if (id[2] == 0x16) return "ICNF7316";
	} else if (vendor == TRAN_FP_SILEAD) {
		if (id[1] == 0x57 && id[2] == 0x61) return "GSL6157";
		if (id[1] == 0x59 && id[2] == 0x61) return "GSL6159";
		if (id[1] == 0x93 && id[2] == 0x61) return "GSL6193";
		if (id[1] == 0x15 && id[2] == 0x70) return "GSL7002";
	}
	return NULL;
}

static inline int tran_fp_identify(const struct tran_fp_transport *bus,
				   enum tran_fp_vendor vendor, struct tran_fp_identity *out)
{
	static const char *const devices[] = { "goodix_fp", "fpsensor", "silead_fp" };
	static const char *const names[] = { "goodix_tee", "chipone_tee", "silead_tee" };
	struct tran_fp_identity result;
	u8 tx[7] = { 0 }, rx[7] = { 0 }, id[4];
	unsigned int bytes;
	int ret;
	if (!bus || !bus->reset || !bus->transfer || !out || (unsigned int)vendor >= TRAN_FP_VENDORS)
		return -EINVAL;
	ret = tran_fp_status(bus->reset(bus->data, vendor == TRAN_FP_SILEAD ? 5000 :
		(vendor == TRAN_FP_CHIPONE ? 2000 : 10000), vendor == TRAN_FP_SILEAD ? 3000 :
		(vendor == TRAN_FP_CHIPONE ? 5000 : 10000)));
	if (ret) return ret;
	if (vendor == TRAN_FP_GOODIX) { tx[0] = 0xf0; bytes = 3; }
	else if (vendor == TRAN_FP_CHIPONE) { tx[0] = 0x08; tx[1] = 0x55; bytes = 6; }
	else { tx[0] = 0xfc; bytes = 7; }
	ret = tran_fp_status(bus->transfer(bus->data, tx, rx, bytes));
	if (ret) return ret;
	if (vendor != TRAN_FP_SILEAD) {
		memset(tx, 0, sizeof(tx)); memset(rx, 0, sizeof(rx));
		if (vendor == TRAN_FP_GOODIX) tx[0] = 0xf1;
		bytes = vendor == TRAN_FP_GOODIX ? 5 : 7;
		ret = tran_fp_status(bus->transfer(bus->data, tx, rx, bytes));
		if (ret) return ret;
	}
	memcpy(id, rx + (vendor == TRAN_FP_GOODIX ? 1 : (vendor == TRAN_FP_SILEAD ? 2 : 0)), 4);
	result = (struct tran_fp_identity){ .vendor = vendor, .chip = tran_fp_chip_name(vendor, id),
		.device = devices[vendor], .name = names[vendor] };
	if (!result.chip) return -ENODEV;
	*out = result;
	return 0;
}
#endif
