/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _SCP_AUDIO_ITER_H
#define _SCP_AUDIO_ITER_H

#include <linux/errno.h>
#include <linux/uio.h>

/* Copy first; the caller commits ring indices under its lock only on success.
 * User copies can sleep, so this helper must not run with that spinlock held.
 * The ring has one PCM producer/consumer; its peer only moves the opposite end.
 */
static inline int scp_audio_copy_iter(char *base, size_t size, size_t offset,
				    struct iov_iter *iter, size_t bytes,
				    bool playback)
{
	size_t first, copied, done;

	if (!base || !size || offset >= size || bytes > size)
		return -EINVAL;
	if (bytes > iov_iter_count(iter))
		return -EFAULT;
	first = bytes < size - offset ? bytes : size - offset;
	copied = playback ? copy_from_iter(base + offset, first, iter) :
			    copy_to_iter(base + offset, first, iter);
	done = copied;
	if (copied != first)
		goto fault;
	copied = playback ? copy_from_iter(base, bytes - first, iter) :
			    copy_to_iter(base, bytes - first, iter);
	done += copied;
	if (copied != bytes - first)
		goto fault;
	return 0;

fault:
	iov_iter_revert(iter, done);
	return -EFAULT;
}

#endif
