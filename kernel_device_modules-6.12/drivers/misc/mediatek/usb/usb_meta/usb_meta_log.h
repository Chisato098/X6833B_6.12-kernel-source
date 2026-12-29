/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _USB_META_LOG_H
#define _USB_META_LOG_H

#define USB_META_LOG_SIZE 2048
#define USB_META_LOG_CHUNK 255

/* Caller serializes access. Keep the stock append/space/wrap format, not its
 * signed-char/strlcpy length overflow. A sysfs write need not be NUL terminated.
 */
static inline void usb_meta_log_append(char *log, size_t *used,
				       const char *data, size_t size)
{
	size_t count = 0;

	while (count < size && count < USB_META_LOG_CHUNK && data[count])
		count++;
	if (*used > USB_META_LOG_SIZE - count - 1)
		*used = 0;
	if (count)
		memcpy(log + *used, data, count);
	*used += count;
	log[(*used)++] = ' ';
}

#endif
