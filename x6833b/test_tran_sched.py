# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the exact scheduler control parsers with ASan and UBSan."""
from pathlib import Path
import subprocess
import tempfile
import unittest


DRIVER = (Path(__file__).resolve().parents[1] /
          'kernel_device_modules-6.12/drivers/misc/transsion/tran_sched')


class TranSchedParserTest(unittest.TestCase):
    def test_complete_bounded_atomic_control_parsers(self):
        code = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "tran_sched_parse.h"
int main(void) {
    struct tran_sched_key keys[4], saved[4];
    int out = 1984;
    char text[128];
    const char *bad[] = {"", "+", "-", "1suffix", "1 2", "--1", "0x1", "1\0junk"};
    for (size_t i = 0; i < sizeof(bad)/sizeof(*bad); i++) {
        assert(tran_sched_parse_number(bad[i], strlen(bad[i]) + (i == 7 ? 5 : 0), &out) < 0);
        assert(out == 1984);
    }
    assert(!tran_sched_parse_number("-2147483648", 11, &out) && out == INT_MIN);
    assert(!tran_sched_parse_number("+2147483647", 11, &out) && out == INT_MAX);
    assert(tran_sched_parse_number("2147483648", 10, &out) == -ERANGE && out == INT_MAX);
    assert(tran_sched_parse_number("-2147483649", 11, &out) == -ERANGE && out == INT_MAX);
    for (int i = -65536; i <= 65536; i++) {
        int len = snprintf(text, sizeof(text), "\t%d\n", i);
        assert(!tran_sched_parse_number(text, len, &out) && out == i);
    }
    memset(keys, 0xa7, sizeof(keys)); memcpy(saved, keys, sizeof(keys));
    assert(tran_sched_parse_keys("a b c d e", 9, keys) == -E2BIG);
    assert(!memcmp(keys, saved, sizeof(keys)));
    assert(tran_sched_parse_keys("a a", 3, keys) == -EINVAL);
    assert(!memcmp(keys, saved, sizeof(keys)));
    assert(tran_sched_parse_keys("a\0b", 3, keys) == -EINVAL);
    assert(!memcmp(keys, saved, sizeof(keys)));
    for (size_t length = 0; length <= 70; length++) {
        char *exact = malloc(length ? length : 1);
        memset(exact, 'x', length);
        int ret = tran_sched_parse_keys(exact, length, keys);
        if (length < 16) assert(!ret);
        else assert(ret == (length > 67 ? -E2BIG : -ENAMETOOLONG));
        free(exact);
    }
    assert(!tran_sched_parse_keys("a b c d\n", 8, keys));
    for (unsigned int i = 0; i < 4; i++) {
        assert(keys[i].comm[0] == 'a' + (int)i && !keys[i].comm[1]);
        assert(!keys[i].pid);
    }
    assert(!tran_sched_parse_keys(" \n\t", 3, keys));
    for (unsigned int i = 0; i < 4; i++) assert(!keys[i].comm[0] && !keys[i].pid);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(dir='/tmp/opencode') as temporary:
            binary = Path(temporary) / 'tran-sched-parse'
            subprocess.run(['cc', '-x', 'c', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-I', DRIVER, '-o', binary, '-'],
                           input=code, text=True, check=True)
            subprocess.run([binary], check=True)
