# SPDX-License-Identifier: GPL-2.0-only
"""Use synthetic serial captures to guard the QEMU boot success criteria."""

from pathlib import Path
import runpy
import unittest


CHECK = runpy.run_path(str(Path(__file__).with_name("boot-smoke.py")))["check_log"]
RELEASE = "6.12.121-android16-7-4k-x6833b-bsp"
SERIAL = f"""[    0.00] Linux version {RELEASE} (test)
[    3.12] Run /init as init process
X6833B-QEMU pid=1 arch=aarch64
X6833B-QEMU uname={RELEASE}
X6833B-QEMU proc+sysfs mounted
X6833B-QEMU done
"""


class BootSmokeTest(unittest.TestCase):
    def test_complete_boot(self):
        CHECK(SERIAL.replace("\n", "\r\n"), RELEASE, [])
        for missing in SERIAL.splitlines():
            with self.assertRaises(ValueError):
                CHECK(SERIAL.replace(missing, ""), RELEASE, [])
        for fatal in ("Kernel panic", "Oops:", "Problem parsing in-kernel X.509 certificate list"):
            with self.assertRaises(ValueError):
                CHECK(fatal + "\n" + SERIAL, RELEASE, [])
        with self.assertRaises(ValueError):
            CHECK(SERIAL, RELEASE + "-wrong", [])
        with self.assertRaises(ValueError):
            CHECK(SERIAL.replace("X6833B-QEMU uname=", "cmdline: X6833B-QEMU uname="), RELEASE, [])

    def test_module_load_order_and_errors(self):
        paths = [Path("phy-mtk-ufs.ko"), Path("ufs-mediatek-mod.ko")]
        messages = "".join(f"X6833B-QEMU loaded /lib/modules/{p.name}\n" for p in paths)
        log = SERIAL.replace("X6833B-QEMU done", messages + "X6833B-QEMU done")
        CHECK(log, RELEASE, paths)
        with self.assertRaises(ValueError):
            CHECK(log, RELEASE, paths[::-1])
        with self.assertRaises(ValueError):
            CHECK(log.replace("loaded", "errno"), RELEASE, paths)
        with self.assertRaises(ValueError):
            CHECK(SERIAL, RELEASE, paths)
