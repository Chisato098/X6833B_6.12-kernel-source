// SPDX-License-Identifier: GPL-2.0-only
/* X6833B tranlog queues and control messages used by the MT6789 vendor. */
#include <linux/compat.h>
#include <linux/cred.h>
#include <linux/fs.h>
#include <linux/kfifo.h>
#include <linux/kobject.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/timekeeping.h>
#include <linux/uio.h>
#include <linux/unaligned.h>

#include "tranlog.h"

/* The 4096-byte daemon read buffer also needs room for its final NUL. */
#define LOG_LIMIT 4095
#define MAX_TIDS 512
#define MAX_CONFIGS 128
#define MAX_NV 64

/* libtranlog writes the fixed part and the text in a single writev(). */
struct log_record {
	char tag[32];
	char timestamp[24];
	u32 flags;
	u32 type;
	u32 length;
	char text[];
};

struct log_queue {
	struct miscdevice dev;
	struct mutex lock;
	wait_queue_head_t wait;
	struct kfifo_rec_ptr_2 fifo;
	unsigned int capacity;
	void *data;
};

struct tid_state {
	s64 id;
	u32 enabled;
	u32 reserved;
};

static_assert(sizeof(struct log_record) == 68);
static_assert(sizeof(struct tid_state) == 16);

static bool is_service(void)
{
	/* The reference rc sets mode 0666. Keep queue reads and configuration
	 * updates private to the system service and root, including on userdebug.
	 */
	uid_t uid = __kuid_val(current_euid());

	return uid == 0 || uid == 1000;
}

static struct log_queue *queue_of(struct file *file)
{
	return container_of(file->private_data, struct log_queue, dev);
}

static ssize_t read_log(struct file *file, char __user *buf, size_t size, loff_t *pos)
{
	struct log_queue *q = queue_of(file);
	unsigned int copied;
	int ret;

	if (!is_service())
		return -EACCES;
	if (!size)
		return 0;
	for (;;) {
		ret = mutex_lock_interruptible(&q->lock);
		if (ret)
			return ret;
		if (!kfifo_is_empty(&q->fifo))
			break;
		mutex_unlock(&q->lock);
		if (file->f_flags & O_NONBLOCK)
			return -EAGAIN;
		ret = wait_event_interruptible(q->wait, !kfifo_is_empty(&q->fifo));
		if (ret)
			return ret;
	}
	if (size < kfifo_peek_len(&q->fifo))
		ret = -EMSGSIZE;
	else {
		ret = kfifo_to_user(&q->fifo, buf, min_t(size_t, size, LOG_LIMIT), &copied);
		if (!ret)
			ret = copied;
	}
	mutex_unlock(&q->lock);
	return ret;
}

static int enqueue(struct log_queue *q, const struct log_record *rec, unsigned int len)
{
	unsigned int written;

	if (len < sizeof(*rec) || len > LOG_LIMIT || rec->length != len - sizeof(*rec) ||
	    !memchr(rec->tag, 0, sizeof(rec->tag)) ||
	    !memchr(rec->timestamp, 0, sizeof(rec->timestamp)))
		return -EINVAL;
	/* Dump messages use a separate 285-byte slot in the V898 reader. */
	if ((rec->type == 4 || rec->type == 5) && len >= 285)
		return -EMSGSIZE;
	mutex_lock(&q->lock);
	written = kfifo_in(&q->fifo, (const unsigned char *)rec, len);
	mutex_unlock(&q->lock);
	if (written != len)
		return -ENOSPC;
	wake_up_interruptible_poll(&q->wait, EPOLLIN | EPOLLRDNORM);
	return len;
}

static ssize_t write_log(struct kiocb *iocb, struct iov_iter *from)
{
	struct log_queue *q = queue_of(iocb->ki_filp);
	size_t len = iov_iter_count(from);
	struct log_record *rec;
	int ret;

	if (!is_service())
		return -EACCES;
	if (len < sizeof(*rec) || len > LOG_LIMIT)
		return -EMSGSIZE;
	rec = kmalloc(len, GFP_KERNEL);
	if (!rec)
		return -ENOMEM;
	ret = copy_from_iter_full(rec, len, from) ? enqueue(q, rec, len) : -EFAULT;
	kfree_sensitive(rec);
	return ret;
}

static __poll_t poll_log(struct file *file, poll_table *wait)
{
	struct log_queue *q = queue_of(file);
	__poll_t status = 0;

	if (!is_service())
		return EPOLLERR;
	poll_wait(file, &q->wait, wait);
	mutex_lock(&q->lock);
	if (!kfifo_is_empty(&q->fifo))
		status = EPOLLIN | EPOLLRDNORM;
	mutex_unlock(&q->lock);
	return status;
}

static const struct file_operations log_fops = {
	.owner = THIS_MODULE,
	.open = stream_open,
	.read = read_log,
	.write_iter = write_log,
	.poll = poll_log,
};

#define TRAN_DEV(_name, _ops) { .minor = MISC_DYNAMIC_MINOR, .name = _name, .fops = _ops }
static struct log_queue queues[] = {
	{ .dev = TRAN_DEV("tranlog_user", &log_fops), .capacity = 256 * 1024 },
	{ .dev = TRAN_DEV("tranlog_kernel", &log_fops), .capacity = 32 * 1024 },
};

/* The kernel queue contains the same 68-byte prefix as writev records. */
static int post_record(const char *tag, u32 flags, u32 type, const void *data, size_t len)
{
	struct log_record *rec;
	struct tm tm;
	int ret;

	if (!tag || !*tag || strnlen(tag, sizeof(rec->tag)) == sizeof(rec->tag))
		return -EINVAL;
	if (len > LOG_LIMIT - sizeof(*rec))
		return -EMSGSIZE;
	rec = kzalloc(sizeof(*rec) + len, GFP_KERNEL);
	if (!rec)
		return -ENOMEM;
	strscpy(rec->tag, tag, sizeof(rec->tag));
	time64_to_tm(ktime_get_real_seconds(), 0, &tm);
	scnprintf(rec->timestamp, sizeof(rec->timestamp), "%04ld-%02d-%02d %02d:%02d:%02d",
		  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
		  tm.tm_hour, tm.tm_min, tm.tm_sec);
	rec->flags = flags;
	rec->type = type;
	rec->length = len;
	memcpy(rec->text, data, len);
	ret = enqueue(&queues[1], rec, sizeof(*rec) + rec->length);
	kfree_sensitive(rec);
	return ret < 0 ? ret : 0;
}

static int __printf(4, 5) post_text(const char *tag, u32 flags, u32 type,
				    const char *fmt, ...)
{
	char *text;
	va_list ap;
	int len, ret;

	if (!fmt)
		return -EINVAL;
	text = kmalloc(1024, GFP_KERNEL);
	if (!text)
		return -ENOMEM;
	va_start(ap, fmt);
	len = vsnprintf(text, 1024, fmt, ap);
	va_end(ap);
	ret = len < 0 || len >= 1024 ? -EMSGSIZE : post_record(tag, flags, type, text, len);
	kfree_sensitive(text);
	return ret;
}

#define TRANLOG_TEXT(fn, flags, type) \
int fn(const char *tag, const char *fmt, ...) \
{ \
	struct va_format vaf; \
	va_list ap; \
	int ret; \
	if (!fmt) \
		return -EINVAL; \
	va_start(ap, fmt); \
	vaf.fmt = fmt; \
	vaf.va = &ap; \
	ret = post_text(tag, flags, type, "%pV", &vaf); \
	va_end(ap); \
	return ret; \
} \
EXPORT_SYMBOL_GPL(fn)

TRANLOG_TEXT(tranlog_local, 1, 1);
TRANLOG_TEXT(tranlog_local_log_nodel, 0x103, 1);
TRANLOG_TEXT(tranlog_dump, 1, 4);
TRANLOG_TEXT(tranlog_setnv_string, 4 | (TRANLOG_STRING << 16), 1);

int tranlog_dump_trigger(const char *tag)
{
	return post_record(tag, 1, 5, "trigger", 7);
}
EXPORT_SYMBOL_GPL(tranlog_dump_trigger);

int tranlog_setnv_s32(const char *name, s32 value, u8 mode)
{
	return post_text(name, 4 | (mode << 8) | (TRANLOG_INT << 16), 1, "%d", value);
}
EXPORT_SYMBOL_GPL(tranlog_setnv_s32);

int tranlog_setnv_s64(const char *name, s64 value, u8 mode)
{
	return post_text(name, 4 | (mode << 8) | (TRANLOG_LL << 16), 1, "%lld", value);
}
EXPORT_SYMBOL_GPL(tranlog_setnv_s64);

static DEFINE_MUTEX(tid_lock);
static s64 tids[MAX_TIDS];
static unsigned int nr_tids;
static bool consent;
static BLOCKING_NOTIFIER_HEAD(tid_chain);

static unsigned int find_tid(s64 id)
{
	unsigned int i;

	for (i = 0; i < nr_tids; i++)
		if (tids[i] == id)
			break;
	return i;
}

bool is_tid_enable(s64 id)
{
	bool enabled;

	mutex_lock(&tid_lock);
	enabled = consent && find_tid(id) < nr_tids;
	mutex_unlock(&tid_lock);
	return enabled;
}
EXPORT_SYMBOL_GPL(is_tid_enable);

/* V908 structured payload: LE32 field count, LE64 ID, LE32 event, then
 * unaligned type/key size/value size (LE32 each), key and value. String
 * lengths include the terminator. Never expose an incomplete field.
 */
#define EVENT_HEADER 16
struct tranlog_msg {
	u32 used, count;
	u8 data[LOG_LIMIT - sizeof(struct log_record)];
};

struct tranlog_msg *alloc_msg(void)
{
	struct tranlog_msg *msg = kzalloc(sizeof(*msg), GFP_KERNEL);

	if (msg)
		msg->used = EVENT_HEADER;
	return msg;
}
EXPORT_SYMBOL_GPL(alloc_msg);

void free_msg(struct tranlog_msg **msg)
{
	if (msg) {
		kfree_sensitive(*msg);
		*msg = NULL;
	}
}
EXPORT_SYMBOL_GPL(free_msg);

static int put_field(struct tranlog_msg **message, const char *key, u32 type,
		     const void *value, size_t size)
{
	struct tranlog_msg *msg;
	size_t key_len;
	u8 *out;

	if (!message || !*message || !key || !*key || !value)
		return -EINVAL;
	msg = *message;
	key_len = strnlen(key, sizeof(msg->data)) + 1;
	if (12 + key_len + size > sizeof(msg->data) - msg->used)
		return -EMSGSIZE;
	out = msg->data + msg->used;
	put_unaligned_le32(type, out);
	put_unaligned_le32(key_len, out + 4);
	put_unaligned_le32(size, out + 8);
	memcpy(out + 12, key, key_len);
	memcpy(out + 12 + key_len, value, size);
	msg->used += 12 + key_len + size;
	msg->count++;
	return 0;
}

int msg_put_int(struct tranlog_msg **msg, const char *key, int value)
{
	__le32 v = cpu_to_le32(value);

	return put_field(msg, key, TRANLOG_INT, &v, sizeof(v));
}
EXPORT_SYMBOL_GPL(msg_put_int);

int msg_put_long(struct tranlog_msg **msg, const char *key, long value)
{
	__le64 v = cpu_to_le64(value);

	return put_field(msg, key, TRANLOG_LONG, &v, sizeof(v));
}
EXPORT_SYMBOL_GPL(msg_put_long);

int msg_put_ll(struct tranlog_msg **msg, const char *key, long long value)
{
	__le64 v = cpu_to_le64(value);

	return put_field(msg, key, TRANLOG_LL, &v, sizeof(v));
}
EXPORT_SYMBOL_GPL(msg_put_ll);

int msg_put_string(struct tranlog_msg **msg, const char *key, const char *value)
{
	if (!value)
		return -EINVAL;
	return put_field(msg, key, TRANLOG_STRING, value, strnlen(value, LOG_LIMIT) + 1);
}
EXPORT_SYMBOL_GPL(msg_put_string);

int submit_msg(struct tranlog_msg **message, u32 event, s64 id, const char *tag)
{
	struct tranlog_msg *msg;

	if (!message || !*message || !(*message)->count || id <= 0)
		return -EINVAL;
	if (!is_tid_enable(id))
		return -EACCES;
	msg = *message;
	put_unaligned_le32(msg->count, msg->data);
	put_unaligned_le64(id, msg->data + 4);
	put_unaligned_le32(event, msg->data + 12);
	return post_record(tag, 1, 2, msg->data, msg->used);
}
EXPORT_SYMBOL_GPL(submit_msg);

int register_athena_notifier(struct notifier_block *nb)
{
	return blocking_notifier_chain_register(&tid_chain, nb);
}
EXPORT_SYMBOL_GPL(register_athena_notifier);

int unregister_athena_notifier(struct notifier_block *nb)
{
	return blocking_notifier_chain_unregister(&tid_chain, nb);
}
EXPORT_SYMBOL_GPL(unregister_athena_notifier);

/* The bulk setter is encoded with size 4, but carries a count followed by
 * that many 64-bit IDs. Copy and validate the full list before publishing it.
 */
static int replace_tids(const s64 __user *arg)
{
	s64 count, *items;
	unsigned int i, j;
	int ret = 0;

	if (get_user(count, arg))
		return -EFAULT;
	if (count < 0 || count > MAX_TIDS)
		return -EINVAL;
	items = memdup_user(arg + 1, count * sizeof(*items));
	if (IS_ERR(items))
		return PTR_ERR(items);
	for (i = 0; i < count; i++) {
		if (items[i] <= 0) {
			ret = -EINVAL;
			goto out;
		}
		for (j = 0; j < i; j++)
			if (items[j] == items[i]) {
				ret = -EINVAL;
				goto out;
			}
	}
	mutex_lock(&tid_lock);
	if (count)
		memcpy(tids, items, count * sizeof(*items));
	nr_tids = count;
	mutex_unlock(&tid_lock);
out:
	kfree(items);
	return ret;
}

static long tid_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	void __user *p = (void __user *)arg;
	struct tid_state state;
	unsigned int i;
	int ret = 0, enabled;

	if (cmd == _IOWR('F', 4, struct tid_state)) {
		if (copy_from_user(&state, p, sizeof(state)))
			return -EFAULT;
		state.enabled = is_tid_enable(state.id);
		state.reserved = 0;
		return copy_to_user(p, &state, sizeof(state)) ? -EFAULT : 0;
	}
	if (!is_service())
		return -EACCES;
	switch (cmd) {
	case _IOW('F', 1, struct tid_state):
		if (copy_from_user(&state, p, sizeof(state)))
			return -EFAULT;
		if (state.id <= 0 || state.enabled > 1)
			return -EINVAL;
		mutex_lock(&tid_lock);
		i = find_tid(state.id);
		if (i < nr_tids && !state.enabled)
			tids[i] = tids[--nr_tids];
		else if (i == nr_tids && state.enabled) {
			if (nr_tids == MAX_TIDS)
				ret = -ENOSPC;
			else
				tids[nr_tids++] = state.id;
		}
		mutex_unlock(&tid_lock);
		break;
	case _IOW('F', 2, int):
		ret = replace_tids(p);
		break;
	case _IO('F', 3):
		mutex_lock(&tid_lock);
		nr_tids = 0;
		mutex_unlock(&tid_lock);
		break;
	case _IOW('F', 6, int):
		if (get_user(enabled, (int __user *)p))
			return -EFAULT;
		if (enabled != 0 && enabled != 1)
			return -EINVAL;
		mutex_lock(&tid_lock);
		consent = enabled;
		mutex_unlock(&tid_lock);
		break;
	case _IO('F', 5):
		break; /* notify without changing the list */
	default:
		return -ENOTTY;
	}
	if (!ret)
		blocking_notifier_call_chain(&tid_chain, 0, NULL);
	return ret;
}

static DEFINE_MUTEX(config_lock);
static char config_data[4096];
static size_t config_len;
static struct tranlog_config configs[MAX_CONFIGS];
static unsigned int nr_configs;
static BLOCKING_NOTIFIER_HEAD(config_chain);

/* The V908 feedback entry returns without publishing any data. Keep the
 * acknowledgement local: count calls without retaining a feature ID.
 */
static atomic64_t acknowledgements = ATOMIC64_INIT(0);

void cloudengine_feed_back(const char *id, int result)
{
	if (id && *id && result == 1)
		atomic64_inc(&acknowledgements);
}
EXPORT_SYMBOL_GPL(cloudengine_feed_back);

int register_cloudengine_notifier(struct notifier_block *nb)
{
	return blocking_notifier_chain_register(&config_chain, nb);
}
EXPORT_SYMBOL_GPL(register_cloudengine_notifier);

int unregister_cloudengine_notifier(struct notifier_block *nb)
{
	return blocking_notifier_chain_unregister(&config_chain, nb);
}
EXPORT_SYMBOL_GPL(unregister_cloudengine_notifier);

static unsigned int find_config(const char *id)
{
	unsigned int i;

	for (i = 0; i < nr_configs; i++)
		if (!strcmp(configs[i].id, id))
			break;
	return i;
}

char *cloudengine_getConfig(const char *id)
{
	unsigned int i;
	char *value = NULL;

	if (!id)
		return NULL;
	mutex_lock(&config_lock);
	i = find_config(id);
	if (i < nr_configs)
		value = kstrdup(configs[i].content, GFP_KERNEL);
	mutex_unlock(&config_lock);
	return value;
}
EXPORT_SYMBOL_GPL(cloudengine_getConfig);

char *cloudengine_getStringByContent(const char *content, const char *key)
{
	char *str, *cur, *item, *value = NULL;

	if (!content || !key || !*key)
		return NULL;
	str = kstrdup(content, GFP_KERNEL);
	if (!str)
		return NULL;
	cur = str;
	while ((item = strsep(&cur, ";"))) {
		char *name = strsep(&item, "+");

		if (item && !strcmp(name, key)) {
			value = kstrdup(item, GFP_KERNEL);
			break;
		}
	}
	kfree(str);
	return value;
}
EXPORT_SYMBOL_GPL(cloudengine_getStringByContent);

char *cloudengine_getStringByID(const char *id, const char *key)
{
	char *config = cloudengine_getConfig(id);
	char *value = cloudengine_getStringByContent(config, key);

	kfree(config);
	return value;
}
EXPORT_SYMBOL_GPL(cloudengine_getStringByID);

int cloudengine_getIntByContent(const char *content, const char *key)
{
	char *text = cloudengine_getStringByContent(content, key);
	int value;

	if (!text || kstrtoint(text, 10, &value))
		value = 0;
	kfree(text);
	return value;
}
EXPORT_SYMBOL_GPL(cloudengine_getIntByContent);

int cloudengine_getIntByID(const char *id, const char *key)
{
	char *config = cloudengine_getConfig(id);
	int value = cloudengine_getIntByContent(config, key);

	kfree(config);
	return value;
}
EXPORT_SYMBOL_GPL(cloudengine_getIntByID);

static long cloud_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	/* LE32 total, LE32 id length, id, LE32 content length, content. */
	void __user *ptr = (void __user *)arg;
	struct tranlog_config row;
	u32 len, idlen, size;
	unsigned int index;
	char *data, *id, *content;
	int ret = -EINVAL;

	if (cmd != _IOW('F', 1, u64))
		return -ENOTTY;
	if (!is_service())
		return -EACCES;
	if (get_user(len, (u32 __user *)ptr))
		return -EFAULT;
	if (len < 13 || len > 12 + 2 * 255)
		return -EINVAL;
	data = memdup_user(ptr, len);
	if (IS_ERR(data))
		return PTR_ERR(data);
	idlen = get_unaligned_le32(data + 4);
	if (get_unaligned_le32(data) != len || !idlen || idlen > 255 || idlen > len - 12)
		goto out;
	size = get_unaligned_le32(data + 8 + idlen);
	if (size > 255 || size != len - 12 - idlen || memchr(data + 8, 0, idlen) ||
	    memchr(data + 12 + idlen, 0, size))
		goto out;
	id = kmemdup_nul(data + 8, idlen, GFP_KERNEL);
	content = kmemdup_nul(data + 12 + idlen, size, GFP_KERNEL);
	if (!id || !content) {
		ret = -ENOMEM;
		goto free_strings;
	}
	/* Retain a private snapshot for synchronous notifications, so callbacks
	 * can also look up settings or receive another update concurrently.
	 */
	data[8 + idlen] = 0;
	row.id = data + 8;
	mutex_lock(&config_lock);
	index = find_config(id);
	if (index == MAX_CONFIGS) {
		mutex_unlock(&config_lock);
		ret = -ENOSPC;
		goto free_strings;
	}
	row.content = kstrdup(content, GFP_KERNEL);
	if (!row.content) {
		mutex_unlock(&config_lock);
		ret = -ENOMEM;
		goto free_strings;
	}
	if (index == nr_configs)
		nr_configs++;
	kfree(configs[index].id);
	kfree(configs[index].content);
	configs[index] = (struct tranlog_config){ id, content };
	mutex_unlock(&config_lock);
	blocking_notifier_call_chain(&config_chain, 0, &row);
	kfree(row.content);
	ret = 0;
	goto out;
free_strings:
	kfree(id);
	kfree(content);
out:
	kfree(data);
	return ret;
}

static ssize_t config_read(struct file *file, char __user *buf, size_t count, loff_t *pos)
{
	int ret;

	if (!is_service())
		return -EACCES;
	mutex_lock(&config_lock);
	if (count < config_len)
		ret = -EMSGSIZE;
	else
		ret = copy_to_user(buf, config_data, config_len) ? -EFAULT : (int)config_len;
	mutex_unlock(&config_lock);
	return ret;
}

static ssize_t config_write(struct kiocb *iocb, struct iov_iter *from)
{
	size_t size = iov_iter_count(from);
	char *data;

	if (!is_service())
		return -EACCES;
	if (!size || size >= sizeof(config_data))
		return -EINVAL;
	data = kmalloc(size, GFP_KERNEL);
	if (!data)
		return -ENOMEM;
	if (!copy_from_iter_full(data, size, from)) {
		kfree_sensitive(data);
		return -EFAULT;
	}
	mutex_lock(&config_lock);
	memcpy(config_data, data, size);
	config_data[size] = 0;
	config_len = size + 1;
	mutex_unlock(&config_lock);
	kfree_sensitive(data);
	return size;
}

static const struct file_operations tid_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = tid_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

static const struct file_operations cloud_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = cloud_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

static const struct file_operations config_fops = {
	.owner = THIS_MODULE,
	.open = stream_open,
	.read = config_read,
	.write_iter = config_write,
};

static struct miscdevice tid_dev = TRAN_DEV("tranlog_ctl", &tid_fops);
static struct miscdevice cloud_dev = TRAN_DEV("tranlog_cloudctl", &cloud_fops);
static struct miscdevice config_dev = TRAN_DEV("tranlog_config", &config_fops);
static struct miscdevice * const devices[] = {
	&queues[0].dev, &queues[1].dev, &tid_dev, &config_dev, &cloud_dev,
};

/* Numeric NV replies are volatile. Persistent storage belongs to userspace. */
static struct kobject *tranv;
static struct {
	char name[32];
	s64 value;
	unsigned int type;
	bool valid;
} nv[MAX_NV];
static unsigned int nr_nv;

static unsigned int find_nv(const char *name)
{
	unsigned int i;

	for (i = 0; i < nr_nv; i++)
		if (!strcmp(nv[i].name, name))
			break;
	return i;
}

int set_nv_watchlist(const char *name, unsigned int type)
{
	unsigned int index;
	int ret = 0;

	if (!name || !*name || strnlen(name, sizeof(nv[0].name)) == sizeof(nv[0].name) ||
	    strpbrk(name, " \t\r\n") || (type != TRANLOG_INT && type != TRANLOG_LONG &&
					    type != TRANLOG_LL))
		return -EINVAL;
	mutex_lock(&config_lock);
	index = find_nv(name);
	if (index == MAX_NV)
		ret = -ENOSPC;
	else if (index < nr_nv)
		ret = -EEXIST;
	else {
		strscpy(nv[index].name, name, sizeof(nv[index].name));
		nv[index].type = type;
		nr_nv++;
	}
	mutex_unlock(&config_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(set_nv_watchlist);

s64 tranlog_getnv_s64(const char *name, s64 fallback)
{
	unsigned int index;
	s64 value = fallback;

	if (!name)
		return fallback;
	mutex_lock(&config_lock);
	index = find_nv(name);
	if (index < nr_nv && nv[index].valid)
		value = nv[index].value;
	mutex_unlock(&config_lock);
	return value;
}
EXPORT_SYMBOL_GPL(tranlog_getnv_s64);

s32 tranlog_getnv_s32(const char *name, s32 fallback)
{
	s64 value = tranlog_getnv_s64(name, fallback);

	if (value < S32_MIN || value > S32_MAX)
		return fallback;
	return value;
}
EXPORT_SYMBOL_GPL(tranlog_getnv_s32);

static ssize_t nvlist_store(struct kobject *kobj, struct kobj_attribute *attr,
			    const char *buf, size_t count)
{
	char input[64], *name, *text;
	unsigned int index;
	s64 value;

	if (!is_service())
		return -EACCES;
	if (!count || count >= sizeof(input) || memchr(buf, 0, count))
		return -EINVAL;
	memcpy(input, buf, count);
	input[count] = 0;
	text = strim(input);
	name = strsep(&text, " \t");
	if (!text || !*name || strlen(name) >= sizeof(nv[0].name) ||
	    kstrtoll(skip_spaces(text), 10, &value))
		return -EINVAL;
	mutex_lock(&config_lock);
	index = find_nv(name);
	if (index == nr_nv) {
		mutex_unlock(&config_lock);
		return -ENOENT;
	}
	if (nv[index].type == TRANLOG_INT && (value < S32_MIN || value > S32_MAX)) {
		mutex_unlock(&config_lock);
		return -ERANGE;
	}
	nv[index].value = value;
	nv[index].valid = true;
	mutex_unlock(&config_lock);
	return count;
}

static struct kobj_attribute nvlist = __ATTR_WO(nvlist);

static void cleanup(unsigned int registered)
{
	unsigned int i;

	while (registered)
		misc_deregister(devices[--registered]);
	if (tranv) {
		sysfs_remove_file(tranv, &nvlist.attr);
		kobject_put(tranv);
	}
	for (i = 0; i < nr_configs; i++) {
		kfree(configs[i].id);
		kfree(configs[i].content);
	}
	for (i = 0; i < ARRAY_SIZE(queues); i++)
		kvfree_sensitive(queues[i].data, queues[i].capacity);
}

static int __init tranlog_init(void)
{
	unsigned int i, registered = 0;
	int ret = -ENOMEM;

	for (i = 0; i < ARRAY_SIZE(queues); i++) {
		struct log_queue *q = &queues[i];

		mutex_init(&q->lock);
		init_waitqueue_head(&q->wait);
		q->data = kvzalloc(q->capacity, GFP_KERNEL);
		if (!q->data)
			goto fail;
		ret = kfifo_init(&q->fifo, q->data, q->capacity);
		if (ret)
			goto fail;
		ret = -ENOMEM;
	}
	tranv = kobject_create_and_add("tranv", kernel_kobj);
	if (!tranv)
		goto fail;
	ret = sysfs_create_file(tranv, &nvlist.attr);
	if (ret)
		goto fail;
	while (registered < ARRAY_SIZE(devices)) {
		ret = misc_register(devices[registered]);
		if (ret)
			goto fail;
		registered++;
	}
	return 0;
fail:
	cleanup(registered);
	return ret;
}

static void __exit tranlog_exit(void)
{
	cleanup(ARRAY_SIZE(devices));
}

module_init(tranlog_init);
module_exit(tranlog_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("X6833B vendor log records, configuration and diagnostic IDs");
