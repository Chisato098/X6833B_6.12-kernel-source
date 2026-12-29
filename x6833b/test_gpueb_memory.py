# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the actual GPUEB layout validator, not a Python reimplementation."""
from pathlib import Path
import subprocess
import tempfile
import unittest


HEADERS = (Path(__file__).resolve().parents[1] /
           'kernel_device_modules-6.12/drivers/gpu/mediatek/gpueb/include')


class GpuebMemoryTest(unittest.TestCase):
    def test_actual_layout_validation_under_sanitizers(self):
        code = r'''
#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include "gpueb_mem_layout.h"
static const char *names[] = { "b0", "b1", "b2", "b3", "b4", "b5", "b6", "b7",
    "b8", "b9", "b10", "b11", "b12", "b13", "b14", "b15", "b16", "b17", "b18", "b19" };
static struct gpueb_mem_layout layout, before;
static int validate(unsigned long long base, unsigned long long size,
                    const unsigned int *cells, size_t count, const char *const *n, size_t nn) {
    memset(&layout, 0xa5, sizeof(layout));
    memcpy(&before, &layout, sizeof(before));
    int ret = gpueb_build_mem_layout(base, size, cells, count, n, nn, &layout);
    if (ret) assert(!memcmp(&before, &layout, sizeof(layout)));
    return ret;
}
int main(void) {
    unsigned int cells[40] = {0, 1};
    assert(gpueb_build_mem_layout(0, 0, cells, 2, names, 1, NULL) == -EINVAL);
    assert(validate(0x80000000, 4096, NULL, 2, names, 1) == -EINVAL);
    assert(validate(0x80000000, 4096, cells, 2, NULL, 1) == -EINVAL);
    for (size_t count = 0; count <= 44; count++) {
        unsigned int *small = calloc(count ? count : 1, sizeof(*small));
        assert(small);
        int ret = validate(0x80000000, 4096, small, count, names, count / 2);
        assert(ret == -EINVAL); /* Zero rows, odd length, duplicate IDs or zero total. */
        free(small);
    }
    for (unsigned int n = 1; n <= 20; n++) {
        unsigned long long total = 0;
        for (unsigned int i = 0; i < n; i++) {
            cells[2 * i] = n - i - 1;
            cells[2 * i + 1] = 17 + cells[2 * i];
            total += cells[2 * i + 1];
        }
        assert(!validate(0x80000000, total, cells, 2*n, names, n));
        unsigned long long off = 0;
        for (unsigned int i = 0; i < n; i++) {
            assert(layout.blocks[i].offset == off && layout.blocks[i].size == 17+i);
            off += 17+i;
        }
        assert(layout.count == n && off == total);
        assert(validate(0x80000000, total-1, cells, 2*n, names, n) == -E2BIG);
        assert(validate(0x80000000, total, cells, 2*n, names, n-1) == -EINVAL);
        for (unsigned int id = n; id <= 255; id++) {
            unsigned int old = cells[0]; cells[0] = id;
            assert(validate(0x80000000, total, cells, 2*n, names, n) == -EINVAL);
            cells[0] = old;
        }
        unsigned int old = cells[0]; cells[0] = UINT_MAX;
        assert(validate(0x80000000, total, cells, 2*n, names, n) == -EINVAL);
        cells[0] = old;
    }
    cells[0] = 0; cells[1] = 1;
    unsigned long long bases[] = { 0, 0x3fffffff, 0x40000000, 0x7ffffffff, 0x800000000, ULLONG_MAX };
    unsigned long long sizes[] = { 0, 1, 2, 0x7c0000000, ULLONG_MAX };
    for (size_t i = 0; i < sizeof(bases)/sizeof(*bases); i++) {
        for (size_t j = 0; j < sizeof(sizes)/sizeof(*sizes); j++) {
            int ret = validate(bases[i], sizes[j], cells, 2, names, 1);
            int valid = bases[i] >= 0x40000000 && bases[i] < 0x800000000 && sizes[j] &&
                sizes[j] <= 0x800000000 - bases[i];
            assert(valid ? !ret : ret == -ERANGE);
        }
    }
    const char *bad[] = { NULL, "b" };
    assert(validate(0x80000000, 4096, cells, 2, bad, 1) == -EINVAL);
    bad[0] = "";
    assert(validate(0x80000000, 4096, cells, 2, bad, 1) == -EINVAL);
    cells[0] = 1; cells[1] = UINT_MAX; cells[2] = 0; cells[3] = UINT_MAX;
    assert(validate(0x80000000, UINT_MAX, cells, 4, names, 2) == -E2BIG);
    assert(!validate(0x80000000, 2ULL*UINT_MAX, cells, 4, names, 2));
    bad[0] = bad[1] = "same";
    assert(validate(0x80000000, 2ULL*UINT_MAX, cells, 4, bad, 2) == -EINVAL);
    cells[1] = 0; cells[3] = 16;
    assert(!validate(0x80000000, 16, cells, 4, names, 2));
    assert(layout.blocks[0].size == 16 && layout.blocks[1].size == 0 && layout.blocks[1].offset == 16);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(dir='/tmp/opencode') as temporary:
            binary = Path(temporary) / 'gpueb-layout'
            subprocess.run(['cc', '-x', 'c', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-I', HEADERS, '-o', binary, '-'],
                           input=code, text=True, check=True)
            subprocess.run([binary], check=True)
