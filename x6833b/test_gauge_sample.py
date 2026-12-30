# SPDX-License-Identifier: GPL-2.0-only
"""MT6358 CAR conversion and V908 gauge units, without hardware."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class GaugeSample(unittest.TestCase):
    def test_car(self):
        src = Path(__file__).resolve().parents[1]
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'car'
            subprocess.run(['cc', '-Wall', '-Wextra', '-Werror', '-O1', '-fsanitize=undefined',
                            '-fno-sanitize-recover=all', '-I', src / 'kernel_device_modules-6.12/drivers/power/supply',
                            '-x', 'c', '-', '-o', exe], input=r'''
#include <assert.h>
#include "tran_gauge_sample.h"
int main(void) {
    int car = 17, fg = 88, q = 19;
    assert(tran_car_uah(0, 0, 0, 1000, &car) == -ERANGE);
    assert(tran_car_uah(0, 0, 100, -1, &car) == -ERANGE);
    assert(tran_car_uah(65536, 0, 100, 1000, &car) == -ERANGE);
    assert(tran_car_uah(0, 32767, 1, INT_MAX, &car) == -ERANGE && car == 17);
    for (unsigned int raw=0; raw<=0xfffff; raw++) {
        for (int sign=0; sign<2; sign++) {
            long long n = sign ? 0xfffff - raw : raw;
            if (n == 0xfffff) n = 0;
            int expected = ((n * 108507 / 1000 / 10 + 5) / 10) * (sign ? -100 : 100);
            assert(!tran_car_uah(((raw & 31) << 11) | 2047, (raw >> 5) | (sign << 15), 100, 1000, &car));
            assert(car == expected);
        }
    }
    assert(!tran_car_uah(0, 1, 50, 1100, &car) && car == 7700);
    assert(tran_gauge_units(0, 100, &q, &fg) == -ERANGE);
    assert(tran_gauge_units(5000000, -101, &q, &fg) == -ERANGE);
    assert(tran_gauge_units(5000001, 100, &q, &fg) == -ERANGE && q == 19 && fg == 88);
    assert(!tran_gauge_units(5000000, -2940000, &q, &fg));
    assert(q == 5000 && fg == -29400);
    assert((-fg * 1000 / (q * 980 / 1000)) / 6 == 1000);
}
''', text=True, check=True)
            subprocess.run([exe], check=True)
