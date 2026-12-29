/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _FS3001_AUDIO_H
#define _FS3001_AUDIO_H

#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/types.h>
#else
#include <errno.h>
#include <stddef.h>
#endif

static inline int fs3001_audio_space(unsigned char byte)
{
	return byte == ' ' || byte == '\t' || byte == '\r' || byte == '\n' ||
	       byte == '\v' || byte == '\f';
}

/* Parse the actual six-decimal-field sysfs ABI without scanf's integer wrap.
 * Reject before multiplication and publish nothing on any malformed command.
 */
static inline int fs3001_parse_audio_command(const char *buffer, size_t length,
					    unsigned int output[6])
{
	static const unsigned int maximum[6] = { 31, 255, 8, 127, 15, 255 };
	unsigned int parsed[6], index, digit, value;
	size_t position = 0;

	if (!buffer || !output || !length || length > 4096)
		return -EINVAL;
	for (index = 0; index < 6; index++) {
		while (position < length && fs3001_audio_space(buffer[position]))
			position++;
		if (position < length && buffer[position] == '+')
			position++;
		if (position == length || buffer[position] < '0' || buffer[position] > '9')
			return -EINVAL;
		value = 0;
		while (position < length && buffer[position] >= '0' && buffer[position] <= '9') {
			digit = buffer[position++] - '0';
			if (value > maximum[index] / 10 ||
			    (value == maximum[index] / 10 && digit > maximum[index] % 10))
				return -EINVAL;
			value = value * 10 + digit;
		}
		parsed[index] = value;
		if (position < length && !fs3001_audio_space(buffer[position]))
			return -EINVAL;
	}
	while (position < length && fs3001_audio_space(buffer[position]))
		position++;
	if (position != length ||
	    (parsed[1] != 255 && (parsed[1] & 15) != 1) ||
	    (parsed[2] != 0 && parsed[2] != 1 && parsed[2] != 2 && parsed[2] != 8))
		return -EINVAL;
	for (index = 0; index < 6; index++)
		output[index] = parsed[index];
	return 0;
}
#endif
