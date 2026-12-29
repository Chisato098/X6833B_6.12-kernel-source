# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the actual boot identity parser, including LK's runtime model rewrite."""
from pathlib import Path
import subprocess
import tempfile
import unittest


HEADER = (Path(__file__).resolve().parents[1] /
          'kernel_device_modules-6.12/drivers/misc/transsion/tkv/tkv_cmdline.h')


class TkvIdentityTest(unittest.TestCase):
    def test_real_lk_identity_exact_tokens_duplicates_and_invalid_addresses(self):
        code = r'''
#include <assert.h>
#include <stdbool.h>
#include <string.h>
#include "tkv_cmdline.h"
int main(void) {
    const char *good = "console=tty0 PN=x6833b_h894 arm64.nomte tkv=4294930432 bootconfig";
    assert(tkv_identity_match("MT6789V/CD", good));
    assert(tkv_identity_match("Infinix X6833B", good));
    assert(tkv_identity_match("Infinix X6833B", "tkv=4294930432"));
    assert(tkv_identity_match("MT6789V/CD", " \tPN=x6833b_h894\r\ntkv=4294930432 \n"));
    assert(!tkv_identity_match("MT6789V/CD", "tkv=4294930432"));
    assert(!tkv_identity_match("MT6789", good));
    assert(!tkv_identity_match("MT6789V/CD-other", good));
    assert(!tkv_identity_match(NULL, good));
    assert(!tkv_identity_match("Infinix X6833B", NULL));
    const char *bad[] = {
        "", "PN=x6833b_h894", "notkv=4294930432 PN=x6833b_h894",
        "tkv=0xffff7000 PN=x6833b_h894", "tkv=-36864 PN=x6833b_h894",
        "tkv=4294930433 PN=x6833b_h894", "tkv=42949304320 PN=x6833b_h894",
        "tkv=04294930432 PN=x6833b_h894", "tkv=4294930432suffix PN=x6833b_h894",
        "tkv=4294930432 tkv=4294930432 PN=x6833b_h894",
        "tkv=4294930432 tkv=0 PN=x6833b_h894", "tkv= PN=x6833b_h894",
        "tkv=4294930432 PN=x6833b_h894x", "tkv=4294930432 PN=other",
        "tkv=4294930432 PN=x6833b_h894 PN=x6833b_h894",
        "tkv=4294930432 PN=other PN=x6833b_h894",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        assert(!tkv_identity_match("MT6789V/CD", bad[i]));
        assert(!tkv_identity_match("Infinix X6833B", bad[i]));
    }
    assert(tkv_argument("fooPN=x6833b_h894", "PN=", "x6833b_h894") == TKV_ARG_ABSENT);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'tkv-parser'
            subprocess.run(['cc', '-x', 'c', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-I', HEADER.parent, '-o', binary, '-'],
                           input=code, text=True, check=True)
            subprocess.run([binary], check=True)
