// SPDX-License-Identifier: GPL-2.0-only
/* QEMU-only client of all 28 ported tranlog exports. Not a production target. */
#include <linux/cred.h>
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/slab.h>
#include "tranlog.h"

static unsigned int tid_events, config_events;
static bool config_error;

static int on_tid(struct notifier_block *nb, unsigned long event, void *data)
{
	tid_events++;
	return NOTIFY_OK;
}

static int on_config(struct notifier_block *nb, unsigned long event, void *data)
{
	const struct tranlog_config *row = data;
	char *text;

	config_events++;
	if (!row || strcmp(row->id, "fixture"))
		return NOTIFY_DONE;
	text = cloudengine_getConfig(row->id);
	if (!text || strcmp(text, row->content))
		config_error = true;
	kfree(text);
	cloudengine_feed_back(row->id, 1);
	return NOTIFY_OK;
}

static struct notifier_block tid_nb = { .notifier_call = on_tid };
static struct notifier_block config_nb = { .notifier_call = on_config };

static int emit_records(void)
{
	struct tranlog_msg *msg = alloc_msg();
	int ret;

	if (!msg)
		return -ENOMEM;
	ret = msg_put_int(&msg, "int", -12) ?: msg_put_long(&msg, "long", 12345678901L) ?:
		msg_put_ll(&msg, "ll", -1234567890123LL) ?: msg_put_string(&msg, "str", "value");
	if (!ret)
		ret = submit_msg(&msg, 7, 123456789, "fixture");
	free_msg(&msg);
	free_msg(&msg);
	if (ret)
		return ret;
	return tranlog_local("fixture", "hello %d", 17) ?:
		tranlog_local_log_nodel("fixture", "%s", "retain") ?:
		tranlog_setnv_s32("fixture32", -123, 2) ?:
		tranlog_setnv_s64("fixture64", -9223372036854775807LL, 3) ?:
		tranlog_setnv_string("fixture", "str %s", "value") ?:
		tranlog_dump("fixture", "%s", "dump-test") ?: tranlog_dump_trigger("fixture");
}

static int check_configs(void)
{
	char *text;
	int ret = 0;

	text = cloudengine_getStringByID("fixture", "enabled");
	if (!text || strcmp(text, "true"))
		ret = -EINVAL;
	kfree(text);
	text = cloudengine_getStringByContent("empty+;value+test;", "empty");
	if (!text || *text)
		ret = -EINVAL;
	kfree(text);
	if (cloudengine_getIntByID("fixture", "count") != 37 ||
	    cloudengine_getIntByContent("count+-21;", "count") != -21 ||
	    cloudengine_getIntByContent("count+bad;", "count") ||
	    cloudengine_getStringByID("missing", "count") ||
	    !config_events || config_error)
		ret = -EINVAL;
	return ret;
}

static long fixture_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	if (__kuid_val(current_euid()))
		return -EACCES;
	switch (cmd) {
	case _IO('T', 1):
		return emit_records();
	case _IO('T', 2):
		return check_configs();
	case _IO('T', 3):
		return tranlog_getnv_s32("fixture32", -1) == 314 &&
			tranlog_getnv_s64("fixture64", -1) == -9223372036854775807LL &&
			tranlog_getnv_s32("fixture64", 17) == 17 &&
			tranlog_getnv_s32("missing", 99) == 99 ? 0 : -EINVAL;
	case _IO('T', 4):
		return tid_events && config_events && !config_error ? 0 : -EINVAL;
	default:
		return -ENOTTY;
	}
}

static const struct file_operations fixture_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = fixture_ioctl,
};

static struct miscdevice fixture = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "tranlog_fixture",
	.mode = 0600,
	.fops = &fixture_fops,
};

static int __init fixture_init(void)
{
	int ret;

	if (tranlog_getnv_s64("missing", 12345678901LL) != 12345678901LL ||
	    is_tid_enable(123456789) || set_nv_watchlist("invalid", 0) != -EINVAL ||
	    msg_put_int(NULL, "key", 1) != -EINVAL || submit_msg(NULL, 0, 1, "test") != -EINVAL)
		return -EINVAL;
	ret = set_nv_watchlist("fixture32", TRANLOG_INT) ?:
		set_nv_watchlist("fixture64", TRANLOG_LL) ?: set_nv_watchlist("fixturelong", TRANLOG_LONG);
	if (ret || set_nv_watchlist("fixture32", TRANLOG_INT) != -EEXIST)
		return -EINVAL;
	ret = register_athena_notifier(&tid_nb);
	if (ret)
		return ret;
	ret = register_cloudengine_notifier(&config_nb);
	if (ret)
		goto tid;
	ret = misc_register(&fixture);
	if (!ret)
		return 0;
	unregister_cloudengine_notifier(&config_nb);
tid:
	unregister_athena_notifier(&tid_nb);
	return ret;
}

static void __exit fixture_exit(void)
{
	misc_deregister(&fixture);
	unregister_cloudengine_notifier(&config_nb);
	unregister_athena_notifier(&tid_nb);
}

module_init(fixture_init);
module_exit(fixture_exit);
MODULE_LICENSE("GPL");
