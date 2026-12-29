/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _FS3001_STREAM_H
#define _FS3001_STREAM_H

#include <linux/types.h>

#define FS3001_STREAM_SLOTS 16
#define FS3001_STREAM_PAYLOAD 1000
#define FS3001_STREAM_BYTES 16384
#define FS3001_STREAM_VALID 0x55
#define FS3001_STREAM_FINISHED 0xaa
#define FS3001_STREAM_INVALID 0xff

/* Stock arm64 layout, independent of the userspace compiler's pointer width.
 * The two historical pointer fields are reserved, zeroed, and NEVER followed.
 */
struct fs3001_stream_slot {
	__u8 status;
	__u8 bit;
	__s16 length;
	__u64 kernel_next;
	__u64 user_next;
	__u8 reg_addr;
	__s8 data[FS3001_STREAM_PAYLOAD];
} __attribute__((packed, aligned(4)));

#ifdef __KERNEL__
struct fs3001;
struct fs3001_stream;

/* Internal module callbacks. No replacement provider or exported fake ABI. */
struct fs3001_stream_ops {
	int (*prepare)(struct fs3001 *fs);
	int (*start)(struct fs3001 *fs);
	int (*poll)(struct fs3001 *fs, bool *running, bool *writable);
	int (*write)(struct fs3001 *fs, const u8 *bytes, size_t length);
	int (*stop)(struct fs3001 *fs);
};

int fs3001_stream_register(struct fs3001 *fs, const struct fs3001_stream_ops *ops);
void fs3001_stream_unregister(struct fs3001 *fs);
#endif
#endif
