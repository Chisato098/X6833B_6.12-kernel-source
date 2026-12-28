/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_TRANLOG_H
#define _X6833B_TRANLOG_H

#include <linux/notifier.h>
#include <linux/types.h>

/* 6.12 in-kernel interfaces. Call from process context. Return buffers from
 * cloudengine_get*() belong to the caller and must be freed with kfree().
 */
struct tranlog_config {
	const char *id;
	const char *content;
};

enum tranlog_type {
	TRANLOG_INT = 1,
	TRANLOG_STRING = 2,
	TRANLOG_LONG = 4,
	TRANLOG_LL = 5,
};

/* Private, single-owner message. Put functions append one key/value pair.
 * The caller retains ownership on success and failure, including submit.
 */
struct tranlog_msg;
struct tranlog_msg *alloc_msg(void);
void free_msg(struct tranlog_msg **msg);
int msg_put_int(struct tranlog_msg **msg, const char *key, int value);
int msg_put_string(struct tranlog_msg **msg, const char *key, const char *value);
int msg_put_long(struct tranlog_msg **msg, const char *key, long value);
int msg_put_ll(struct tranlog_msg **msg, const char *key, long long value);
int submit_msg(struct tranlog_msg **msg, u32 event, s64 id, const char *tag);

int __printf(2, 3) tranlog_local(const char *tag, const char *fmt, ...);
int __printf(2, 3) tranlog_local_log_nodel(const char *tag, const char *fmt, ...);
int __printf(2, 3) tranlog_dump(const char *tag, const char *fmt, ...);
int tranlog_dump_trigger(const char *tag);
bool is_tid_enable(s64 id);
int register_athena_notifier(struct notifier_block *nb);
int unregister_athena_notifier(struct notifier_block *nb);
int register_cloudengine_notifier(struct notifier_block *nb);
int unregister_cloudengine_notifier(struct notifier_block *nb);
void cloudengine_feed_back(const char *id, int result);
char *cloudengine_getConfig(const char *id);
char *cloudengine_getStringByContent(const char *content, const char *key);
char *cloudengine_getStringByID(const char *id, const char *key);
int cloudengine_getIntByContent(const char *content, const char *key);
int cloudengine_getIntByID(const char *id, const char *key);
s32 tranlog_getnv_s32(const char *name, s32 fallback);
s64 tranlog_getnv_s64(const char *name, s64 fallback);
int set_nv_watchlist(const char *name, unsigned int type);
int tranlog_setnv_s32(const char *name, s32 value, u8 mode);
int tranlog_setnv_s64(const char *name, s64 value, u8 mode);
int __printf(2, 3) tranlog_setnv_string(const char *name, const char *fmt, ...);

#endif
