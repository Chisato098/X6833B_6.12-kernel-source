/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _FS3001_BOOTARGS_H
#define _FS3001_BOOTARGS_H

#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/types.h>
#else
#include <errno.h>
#include <stddef.h>
#include <string.h>
#endif

/* AArch64 COMMAND_LINE_SIZE, including the terminating NUL. */
#define FS3001_BOOTARGS_MAX 2048U

static inline int fs3001_boot_space(unsigned char byte)
{
	return byte == ' ' || byte == '\t' || byte == '\r' || byte == '\n' ||
	       byte == '\v' || byte == '\f';
}

/* Read the actual DT string extent, not a cached or unbounded command line.
 * Accept one complete, unsigned base-0 byte token. Never publish partial output
 * or treat an invalid/duplicate value as an absent bootloader calibration.
 */
static inline int fs3001_parse_boot_f0(const char *buffer, size_t length,
				     unsigned int *trim)
{
	static const char key[] = "fs3001_lk_f0_cali=";
	size_t position = 0, start, end, digit_position;
	unsigned int value = 0, base, digit;
	int found = 0, quoted;

	if (!buffer || !trim || !length)
		return -EINVAL;
	if (length > FS3001_BOOTARGS_MAX)
		return -E2BIG;
	if (memchr(buffer, '\0', length) != buffer + length - 1)
		return -EINVAL;
	length--;
	while (position < length) {
		while (position < length && fs3001_boot_space(buffer[position]))
			position++;
		start = position;
		quoted = 0;
		while (position < length) {
			if (buffer[position] == '"')
				quoted = !quoted;
			if (!quoted && fs3001_boot_space(buffer[position]))
				break;
			position++;
		}
		if (quoted)
			return -EINVAL;
		end = position;
		if (end - start < sizeof(key) - 1 ||
		    memcmp(buffer + start, key, sizeof(key) - 1))
			continue;
		if (found)
			return -EINVAL;
		found = 1;
		digit_position = start + sizeof(key) - 1;
		if (digit_position == end)
			return -EINVAL;
		base = 10;
		if (buffer[digit_position] == '0') {
			base = 8;
			if (end - digit_position >= 2 &&
			    (buffer[digit_position + 1] == 'x' || buffer[digit_position + 1] == 'X')) {
				base = 16;
				digit_position += 2;
				if (digit_position == end)
					return -EINVAL;
			}
		}
		for (; digit_position < end; digit_position++) {
			unsigned char byte = buffer[digit_position];

			if (byte >= '0' && byte <= '9')
				digit = byte - '0';
			else if (byte >= 'a' && byte <= 'f')
				digit = byte - 'a' + 10;
			else if (byte >= 'A' && byte <= 'F')
				digit = byte - 'A' + 10;
			else
				return -EINVAL;
			if (digit >= base)
				return -EINVAL;
			if (value > (255U - digit) / base)
				return -ERANGE;
			value = value * base + digit;
		}
	}
	if (!found)
		return -ENODATA;
	*trim = value;
	return 0;
}
#endif
