/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _FS3001_CONTROL_H
#define _FS3001_CONTROL_H

#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/types.h>
#else
#include <errno.h>
#include <stddef.h>
#endif

static inline int fs3001_control_space(unsigned char byte)
{
	return byte == ' ' || byte == '\t' || byte == '\r' || byte == '\n' ||
	       byte == '\v' || byte == '\f';
}

/* The inherited hexadecimal sysfs ABI has at most ten fields. scanf silently
 * wraps oversized input and accepts trailing commands; parse the exact extent
 * and commit only a complete, bounded request instead.
 */
static inline int fs3001_parse_hex_fields(const char *buffer, size_t length,
					unsigned int *output, unsigned int fields,
					unsigned int maximum)
{
	unsigned int parsed[10], i, digit, value;
	size_t position = 0, start;

	if (!buffer || !output || !length || length > 4096 || !fields || fields > 10)
		return -EINVAL;
	for (i = 0; i < fields; i++) {
		while (position < length && fs3001_control_space(buffer[position]))
			position++;
		if (position < length && buffer[position] == '+')
			position++;
		if (length - position >= 2 && buffer[position] == '0' &&
		    (buffer[position + 1] == 'x' || buffer[position + 1] == 'X'))
			position += 2;
		start = position;
		value = 0;
		while (position < length && !fs3001_control_space(buffer[position])) {
			unsigned char byte = buffer[position++];

			if (byte >= '0' && byte <= '9')
				digit = byte - '0';
			else if (byte >= 'a' && byte <= 'f')
				digit = byte - 'a' + 10;
			else if (byte >= 'A' && byte <= 'F')
				digit = byte - 'A' + 10;
			else
				return -EINVAL;
			if (digit > maximum || value > (maximum - digit) / 16)
				return -ERANGE;
			value = value * 16 + digit;
		}
		if (position == start)
			return -EINVAL;
		parsed[i] = value;
	}
	while (position < length && fs3001_control_space(buffer[position]))
		position++;
	if (position != length)
		return -EINVAL;
	for (i = 0; i < fields; i++)
		output[i] = parsed[i];
	return 0;
}
#endif
