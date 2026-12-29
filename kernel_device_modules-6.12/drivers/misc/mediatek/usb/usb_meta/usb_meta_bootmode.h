/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _USB_META_BOOTMODE_H
#define _USB_META_BOOTMODE_H

/* Only a unique, complete bootloader token may activate factory USB. */
static inline int usb_meta_bootmode(const char *args)
{
	const char key[] = "usbconfig=";
	int mode = 0;
	bool seen = false;

	if (!args)
		return 0;
	while (*args) {
		size_t len;

		args += strspn(args, " \t\r\n");
		len = strcspn(args, " \t\r\n");
		if (len >= sizeof(key) - 1 &&
		    !strncmp(args, key, sizeof(key) - 1)) {
			if (seen || len != sizeof(key) ||
			    (args[len - 1] != '1' && args[len - 1] != '2'))
				return 0;
			seen = true;
			mode = args[len - 1] - '0';
		}
		args += len;
	}
	return mode;
}

#endif
