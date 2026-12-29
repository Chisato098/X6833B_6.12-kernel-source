/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _TRAN_SCHED_PARSE_H
#define _TRAN_SCHED_PARSE_H

#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/limits.h>
#include <linux/string.h>
#else
#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <string.h>
#endif
#include "tran_sched.h"

static inline int tran_sched_space(unsigned char c)
{
	return c == ' ' || (c >= '\t' && c <= '\r');
}

/* Parse the complete write, never a truncated prefix or an embedded-NUL tail.
 * Output is unchanged on failure, including overflow and copy-independent errors.
 */
static inline int tran_sched_parse_number(const char *data, size_t len, int *out)
{
	size_t first = 0, last = len, i;
	unsigned int value = 0, limit;
	int negative = 0;

	if (!data || !out || !len)
		return -EINVAL;
	if (len > 31)
		return -E2BIG;
	while (first < last && tran_sched_space(data[first]))
		first++;
	while (last > first && tran_sched_space(data[last - 1]))
		last--;
	if (first == last)
		return -EINVAL;
	if (data[first] == '-' || data[first] == '+')
		negative = data[first++] == '-';
	if (first == last)
		return -EINVAL;
	limit = (unsigned int)INT_MAX + negative;
	for (i = first; i < last; i++) {
		unsigned int digit = (unsigned char)data[i] - '0';

		if (digit > 9)
			return -EINVAL;
		if (value > (limit - digit) / 10)
			return -ERANGE;
		value = value * 10 + digit;
	}
	if (negative && value == (unsigned int)INT_MAX + 1U)
		*out = INT_MIN;
	else
		*out = negative ? -(int)value : (int)value;
	return 0;
}

static inline int tran_sched_parse_keys(const char *data, size_t len,
				       struct tran_sched_key out[TRAN_SCHED_KEYS])
{
	struct tran_sched_key draft[TRAN_SCHED_KEYS] = { 0 };
	size_t pos = 0, first, size;
	unsigned int count = 0, i;

	if (!data || !out)
		return -EINVAL;
	if (len > 67)
		return -E2BIG;
	while (pos < len) {
		while (pos < len && tran_sched_space(data[pos]))
			pos++;
		if (pos == len)
			break;
		if (count == TRAN_SCHED_KEYS)
			return -E2BIG;
		first = pos;
		while (pos < len && !tran_sched_space(data[pos])) {
			if (!data[pos])
				return -EINVAL;
			pos++;
		}
		size = pos - first;
		if (size >= TRAN_SCHED_COMM)
			return -ENAMETOOLONG;
		memcpy(draft[count].comm, data + first, size);
		for (i = 0; i < count; i++)
			if (!strcmp(draft[i].comm, draft[count].comm))
				return -EINVAL;
		count++;
	}
	memcpy(out, draft, sizeof(draft));
	return 0;
}
#endif
