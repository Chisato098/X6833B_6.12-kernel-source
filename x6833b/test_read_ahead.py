# SPDX-License-Identifier: GPL-2.0-only
"""Test the stock size thresholds independently of the Linux hook wrappers."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class ReadAheadWindowTest(unittest.TestCase):
    def test_all_stock_boundaries_and_smaller_device_limits(self):
        header = (Path(__file__).resolve().parents[1] /
                  'kernel_device_modules-6.12/drivers/misc/transsion/read_ahead/window.h')
        code = '''#include <assert.h>
#include <limits.h>
#include "window.h"
int main(void) {
    for (unsigned long size = 1; size <= 1048577; size++) {
        unsigned long expected = size <= 32768 ? 4 : size <= 65536 ? 8 :
            size <= 131072 ? 16 : size <= 262144 ? 32 : size <= 524288 ? 64 :
            size <= 1048576 ? 128 : 256;
        assert(tran_window(size, 1024) == expected);
        for (unsigned long limit = 0; limit <= 128; limit = limit ? limit * 2 : 1)
            assert(tran_window(size, limit) == (expected < limit ? expected : limit));
    }
    assert(tran_window(ULLONG_MAX, 1024) == 256);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as t:
            executable = Path(t) / 'window'
            subprocess.run(['cc', '-x', 'c', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-I', header.parent, '-o', executable, '-'],
                           input=code, text=True, check=True)
            subprocess.run([executable], check=True)
