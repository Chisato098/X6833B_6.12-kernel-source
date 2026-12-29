# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the exact factory-mode token parser under ASan and UBSan."""
from pathlib import Path
import subprocess
import tempfile
import unittest


DRIVER = (Path(__file__).resolve().parents[1] /
          'kernel_device_modules-6.12/drivers/misc/mediatek/usb/usb_meta')


class UsbMetaBootmodeTest(unittest.TestCase):
    def test_real_stock_log_format_is_bounded_and_wraps_without_an_overread(self):
        code = r'''
#include <assert.h>
#include <stddef.h>
#include <string.h>
#include "usb_meta_log.h"
int main(void) {
    struct { unsigned char before; char log[USB_META_LOG_SIZE]; unsigned char after; } s = {0};
    s.before = 0xab; s.after = 0xcd;
    size_t used = 0;
    char full[4096];
    memset(full, 'x', sizeof(full)); /* deliberately not NUL terminated */
    usb_meta_log_append(s.log, &used, "abc", 3);
    assert(used == 4 && !memcmp(s.log, "abc ", 4));
    usb_meta_log_append(s.log, &used, "d\0e", 3);
    assert(used == 6 && !memcmp(s.log, "abc d ", 6));
    used = 0;
    for (int i = 0; i < 8; i++) usb_meta_log_append(s.log, &used, full, sizeof(full));
    assert(used == USB_META_LOG_SIZE);
    usb_meta_log_append(s.log, &used, "next", 4);
    assert(used == 5 && !memcmp(s.log, "next ", 5));
    for (size_t size = 0; size <= sizeof(full); size++) {
        usb_meta_log_append(s.log, &used, full, size);
        assert(used > 0 && used <= USB_META_LOG_SIZE);
        assert(s.log[used - 1] == ' ');
        assert(s.before == 0xab && s.after == 0xcd);
    }
    return 0;
}
'''
        self.compile_and_run(code, 'usb-meta-log')

    def test_only_complete_unique_factory_tokens_are_active(self):
        code = r'''
#include <assert.h>
#include <stdbool.h>
#include <string.h>
#include "usb_meta_bootmode.h"
int main(void) {
    assert(usb_meta_bootmode(NULL) == 0);
    assert(usb_meta_bootmode("usbconfig=1") == 1);
    assert(usb_meta_bootmode("console=tty0 usbconfig=2 bootconfig") == 2);
    assert(usb_meta_bootmode(" \tusbconfig=1\r\n") == 1);
    const char *bad[] = {
        "", " ", "usbconfig=", "usbconfig=0", "usbconfig=3",
        "usbconfig=12", "usbconfig=1suffix", "notusbconfig=1",
        "foo=usbconfig=2", "usbconfig=1 usbconfig=1",
        "usbconfig=2 usbconfig=1", "usbconfig=1 usbconfig=0",
        "usbconfig=0 usbconfig=1", "usbconfig= usbconfig=2",
        "usbconfig=+1", "usbconfig=-1", "usbconfig=01",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++)
        assert(usb_meta_bootmode(bad[i]) == 0);
    assert(usb_meta_bootmode("notusbconfig=2 usbconfig=1") == 1);
    return 0;
}
'''
        self.compile_and_run(code, 'usb-meta-parser')

    def compile_and_run(self, code, name):
        with tempfile.TemporaryDirectory(dir='/tmp/opencode') as directory:
            binary = Path(directory) / name
            subprocess.run(['cc', '-x', 'c', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-I', DRIVER, '-o', binary, '-'],
                           input=code, text=True, check=True)
            subprocess.run([binary], check=True)
