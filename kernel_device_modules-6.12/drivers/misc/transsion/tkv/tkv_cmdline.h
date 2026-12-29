/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_TKV_CMDLINE_H
#define _X6833B_TKV_CMDLINE_H

/* Callers supply bool, size_t and the string helpers (kernel or host tests). */
enum tkv_arg_state {
	TKV_ARG_ABSENT,
	TKV_ARG_MATCH,
	TKV_ARG_INVALID,
};

static inline enum tkv_arg_state tkv_argument(const char *args, const char *key,
					     const char *value)
{
	enum tkv_arg_state state = TKV_ARG_ABSENT;
	size_t keylen = strlen(key), valuelen = strlen(value), n;

	if (!args)
		return state;
	while (*args) {
		n = strcspn(args, " \t\r\n");
		if (n >= keylen && !memcmp(args, key, keylen)) {
			if (state != TKV_ARG_ABSENT || n != keylen + valuelen ||
			    memcmp(args + keylen, value, valuelen))
				return TKV_ARG_INVALID;
			state = TKV_ARG_MATCH;
		}
		args += n;
		if (*args)
			args++;
	}
	return state;
}

static inline bool tkv_identity_match(const char *model, const char *args)
{
	enum tkv_arg_state board;

	if (!model || tkv_argument(args, "tkv=", "4294930432") != TKV_ARG_MATCH)
		return false;
	board = tkv_argument(args, "PN=", "x6833b_h894");
	if (board == TKV_ARG_INVALID)
		return false;
	if (!strcmp(model, "Infinix X6833B"))
		return true;
	/* LK rewrites model-external-name to the SoC part number. Require the
	 * exact X6833B board token as well; a generic MT6789 is not sufficient.
	 */
	return !strcmp(model, "MT6789V/CD") && board == TKV_ARG_MATCH;
}

#endif
