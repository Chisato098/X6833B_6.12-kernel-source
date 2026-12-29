/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _FS3001_FIRMWARE_H
#define _FS3001_FIRMWARE_H

/* This edition uses a checksum, a 12-bit SRAM base and a four-byte header.
 * Reject unrepresentable layouts rather than truncating addresses or lengths.
 * Caller provides errno, size_t and bool definitions; also tested in userspace.
 */
#define FS3001_RAM_HEADER 4
#define FS3001_RAM_LIMIT 0x1000

struct fs3001_fw_layout {
	unsigned int base;
	unsigned int checksum;
	size_t payload;
};

static inline int fs3001_validate_firmware(const unsigned char *data, size_t size,
					  struct fs3001_fw_layout *layout)
{
	unsigned int sum = 0, base, expected;
	size_t i, payload;

	if (!data || !layout || size <= FS3001_RAM_HEADER)
		return -EINVAL;
	if (size > FS3001_RAM_LIMIT + FS3001_RAM_HEADER)
		return -EFBIG;
	base = (unsigned int)data[2] << 8 | data[3];
	payload = size - FS3001_RAM_HEADER;
	if (base < 4 || base >= FS3001_RAM_LIMIT || payload > FS3001_RAM_LIMIT - base)
		return -EINVAL;
	for (i = 2; i < size; i++)
		sum = (sum + data[i]) & 0xffff;
	expected = (unsigned int)data[0] << 8 | data[1];
	if (sum != expected)
		return -EBADMSG;
	layout->base = base;
	layout->checksum = sum;
	layout->payload = payload;
	return 0;
}

#endif
