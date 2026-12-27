// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2024 Transsion Inc.
 * Transsion TNE queue, adapted from the GPL X6871 reconstruction in
 * ramabondanp/alps-kernel_device_modules@701c96fc85841ce37b66dade93104088e3b037e5.
 * The X6833B service uses the earlier 1000-byte record without a name field.
 */

#include <linux/fs.h>
#include <linux/list.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

#include "tnek.h"

#define TNEK_DEPTH 9

struct tnek_message {
	char tag[30];
	u8 pad[2];
	u64 type;
	s32 pid;
	char data[256];
	u8 reserved[700];
};

struct tnek_api_list_node {
	struct list_head list;
	struct tnek_message msg;
};

static_assert(offsetof(struct tnek_message, type) == 32);
static_assert(offsetof(struct tnek_message, pid) == 40);
static_assert(offsetof(struct tnek_message, data) == 44);
static_assert(sizeof(struct tnek_message) == 1000);

static LIST_HEAD(requests);
static DEFINE_SPINLOCK(queue_lock);
static DECLARE_WAIT_QUEUE_HEAD(read_wait);
static int depth;

void tnek_free_node(struct tnek_api_list_node *node)
{
	kfree(node);
}
EXPORT_SYMBOL(tnek_free_node);

/* Caller holds queue_lock. Ownership of a detached record passes to it. */
static struct tnek_api_list_node *dequeue_locked(void)
{
	struct tnek_api_list_node *node;

	node = list_first_entry_or_null(&requests, struct tnek_api_list_node, list);
	if (node) {
		list_del(&node->list);
		depth--;
	}
	return node;
}

struct tnek_api_list_node *tnek_get_node_from_list(void)
{
	struct tnek_api_list_node *node;
	unsigned long flags;

	spin_lock_irqsave(&queue_lock, flags);
	node = dequeue_locked();
	spin_unlock_irqrestore(&queue_lock, flags);
	return node;
}
EXPORT_SYMBOL(tnek_get_node_from_list);

int tnek_get_tne_queue_len(void)
{
	unsigned long flags;
	int len;

	spin_lock_irqsave(&queue_lock, flags);
	len = depth;
	spin_unlock_irqrestore(&queue_lock, flags);
	return len;
}
EXPORT_SYMBOL(tnek_get_tne_queue_len);

static int enqueue(const char *tag, u64 type, int pid, const char *data, gfp_t gfp)
{
	struct tnek_api_list_node *node, *old = NULL;
	unsigned long flags;

	node = kzalloc(sizeof(*node), gfp);
	if (!node)
		return -ENOMEM;
	node->msg.type = type;
	node->msg.pid = pid;
	strscpy(node->msg.tag, tag ?: "K_Unknown", sizeof(node->msg.tag));
	if (data)
		strscpy(node->msg.data, data, sizeof(node->msg.data));

	spin_lock_irqsave(&queue_lock, flags);
	if (depth == TNEK_DEPTH)
		old = dequeue_locked();
	list_add_tail(&node->list, &requests);
	depth++;
	spin_unlock_irqrestore(&queue_lock, flags);
	tnek_free_node(old);
	wake_up_interruptible_poll(&read_wait, EPOLLIN | EPOLLRDNORM);
	return 0;
}

void tnek_caller_api(const char *tag, u64 type, int pid, const char *data)
{
	/* Kernel diagnostic producers may be running in atomic context. */
	enqueue(tag, type, pid, data, GFP_ATOMIC);
}
EXPORT_SYMBOL(tnek_caller_api);

void tnek_api_exit(void)
{
	struct tnek_api_list_node *node, *next;
	unsigned long flags;
	LIST_HEAD(old);

	spin_lock_irqsave(&queue_lock, flags);
	list_splice_init(&requests, &old);
	depth = 0;
	spin_unlock_irqrestore(&queue_lock, flags);
	list_for_each_entry_safe(node, next, &old, list)
		tnek_free_node(node);
}
EXPORT_SYMBOL(tnek_api_exit);

int tnek_api_init(void)
{
	/* Also handle a provider reset after the initial registration. */
	tnek_api_exit();
	return 0;
}
EXPORT_SYMBOL(tnek_api_init);

static ssize_t tnek_read(struct file *file, char __user *buf, size_t count,
			 loff_t *pos)
{
	struct tnek_api_list_node *node;
	int ret;

	if (count < sizeof(struct tnek_message))
		return -ENOMEM;
	for (;;) {
		node = tnek_get_node_from_list();
		if (node)
			break;
		if (file->f_flags & O_NONBLOCK)
			return -EAGAIN;
		ret = wait_event_interruptible(read_wait, tnek_get_tne_queue_len());
		if (ret)
			return ret;
	}
	ret = sizeof(node->msg);
	if (copy_to_user(buf, &node->msg, sizeof(node->msg)))
		ret = -EFAULT;
	tnek_free_node(node);
	return ret;
}

static ssize_t tnek_write(struct file *file, const char __user *buf, size_t count,
			  loff_t *pos)
{
	struct tnek_message *msg;
	int ret;

	if (count != sizeof(*msg))
		return -EPERM;
	msg = memdup_user(buf, sizeof(*msg));
	if (IS_ERR(msg))
		return PTR_ERR(msg);
	msg->tag[sizeof(msg->tag) - 1] = '\0';
	msg->data[sizeof(msg->data) - 1] = '\0';
	/* Rebuild the record: never copy user padding into the event queue. */
	ret = enqueue(msg->tag, msg->type, msg->pid, msg->data, GFP_KERNEL);
	kfree(msg);
	/* A successful V908 write acknowledges one event with zero. */
	return ret;
}

static __poll_t tnek_poll(struct file *file, poll_table *wait)
{
	poll_wait(file, &read_wait, wait);
	return tnek_get_tne_queue_len() ? EPOLLIN | EPOLLRDNORM : 0;
}

static const struct file_operations tnek_fops = {
	.owner = THIS_MODULE,
	.open = nonseekable_open,
	.read = tnek_read,
	.write = tnek_write,
	.poll = tnek_poll,
};

static struct miscdevice tnek_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "tnek",
	.fops = &tnek_fops,
};

static int __init tnek_init(void)
{
	tnek_api_init();
	return misc_register(&tnek_misc);
}

static void __exit tnek_exit(void)
{
	misc_deregister(&tnek_misc);
	tnek_api_exit();
}

module_init(tnek_init);
module_exit(tnek_exit);

MODULE_DESCRIPTION("Transsion TNE event queue for Infinix X6833B");
MODULE_LICENSE("GPL v2");
