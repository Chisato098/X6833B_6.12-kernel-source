/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_TRAN_CHARGE_ACCOUNT_H
#define _X6833B_TRAN_CHARGE_ACCOUNT_H

#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/limits.h>
#include <linux/string.h>
#include <linux/types.h>
#else
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#endif

/* Whole unquoted boot token only. A quoted substring must not turn on factory
 * charging mode. Publish only after checking the entire bounded property.
 */
static inline int tran_parse_aging_bootargs(const char *args, size_t bytes, bool *out)
{
	static const char key[] = "tran_aging_mode=";
	bool value = false, found = false;
	size_t i = 0;

	if (!args || !out || !bytes || bytes > 2048 || args[bytes - 1] ||
	    memchr(args, 0, bytes - 1))
		return -EINVAL;
	while (i < bytes - 1) {
		size_t start, length;
		bool quoted = false, had_quote = false;

		while (i < bytes - 1 && (args[i] == ' ' || args[i] == '\t' || args[i] == '\n'))
			i++;
		start = i;
		while (i < bytes - 1) {
			char c = args[i];

			if (c == '"') {
				quoted = !quoted;
				had_quote = true;
			}
			if (!quoted && (c == ' ' || c == '\t' || c == '\n'))
				break;
			i++;
		}
		if (quoted)
			return -EINVAL;
		length = i - start;
		if (length < sizeof(key) - 1 || memcmp(args + start, key, sizeof(key) - 1))
			continue;
		if (found || had_quote || length != sizeof(key) ||
		    (args[start + sizeof(key) - 1] != '0' && args[start + sizeof(key) - 1] != '1'))
			return -EINVAL;
		value = args[start + sizeof(key) - 1] == '1';
		found = true;
	}
	*out = value;
	return 0;
}

struct tran_pcb_curve {
	unsigned int t1, slope1, t2, slope2, floor;
};

/* Probe validates nonnegative, increasing thresholds <=160 and INT_MAX slopes.
 * Keep comparisons signed: a subzero temperature must not become a huge u32.
 */
static inline unsigned int tran_pcb_limit(const struct tran_pcb_curve *c,
		int temperature, unsigned int requested, unsigned int *maximum_delta)
{
	unsigned long long reduction = 0;
	unsigned int cap, delta;

	if (temperature > (int)c->t1) {
		int first = temperature < (int)c->t2 ? temperature : (int)c->t2;

		reduction = (unsigned long long)(first - (int)c->t1) * c->slope1;
	}
	if (temperature > (int)c->t2)
		reduction += (unsigned long long)(temperature - (int)c->t2) * c->slope2;
	delta = reduction > UINT_MAX ? UINT_MAX : (unsigned int)reduction;
	if (delta > *maximum_delta)
		*maximum_delta = delta;
	cap = requested > *maximum_delta ? requested - *maximum_delta : 0;
	if (cap < c->floor)
		cap = c->floor;
	return cap < requested ? cap : requested;
}

struct tran_plug_counter {
	unsigned int committed, target;
	bool sampled, online, pending;
};

/* The caller serializes a dedicated, exclusively owned writable cell. read()
 * returns 0/errno, write() returns BYTES/errno as nvmem_cell_write does. The
 * absolute target survives an uncertain write; readback precedes every retry so
 * a delivered-but-reported-failed write never increments the same edge twice.
 */
struct tran_plug_store {
	void *data;
	int (*read)(void *data, unsigned int *count);
	int (*write)(void *data, unsigned int count);
};

static inline int tran_plug_account(struct tran_plug_counter *counter, bool online,
		const struct tran_plug_store *store)
{
	unsigned int actual;
	int ret;

	if (counter->sampled && !counter->online && online) {
		if (counter->target >= INT_MAX)
			return -EOVERFLOW;
		counter->target++;
		counter->pending = true;
	}
	counter->sampled = true;
	counter->online = online;
	if (!counter->pending)
		return 0;
	ret = store->read(store->data, &actual);
	if (ret)
		return ret < 0 ? ret : -EIO;
	/* A different writer/corrupt value is never silently overwritten. */
	if (actual < counter->committed || actual > counter->target)
		return -ESTALE;
	if (actual != counter->target) {
		ret = store->write(store->data, counter->target);
		if (ret != 4)
			return ret < 0 ? ret : -EIO;
		ret = store->read(store->data, &actual);
		if (ret)
			return ret < 0 ? ret : -EIO;
		if (actual != counter->target)
			return -EIO;
	}
	counter->committed = counter->target;
	counter->pending = false;
	return 0;
}

#endif
