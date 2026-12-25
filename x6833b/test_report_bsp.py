"""Exercise the BSP report with relocatable AArch64 ELF fixtures."""

import runpy
import subprocess
import tempfile
import unittest
from pathlib import Path


REPORT = runpy.run_path(str(Path(__file__).with_name("report-bsp.py")))
MAGIC = "6.12.121-x6833b-bsp SMP preempt mod_unload modversions aarch64"


class BspReportTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

    def module(self, directory, name, depends="", magic=MAGIC):
        parent = self.root / directory
        parent.mkdir(exist_ok=True)
        module = parent / name
        normalized = REPORT["module_name"](name)
        src = ('__attribute__((used, section(".modinfo"))) static const char info[] = '
               f'"name={normalized}\\0vermagic={magic}\\0depends={depends}";')
        subprocess.run(["clang", "--target=aarch64-linux-gnu", "-x", "c", "-c", "-",
                        "-o", str(module)], check=True, input=src, text=True)

    def dependency_order(self):
        modules = REPORT["inventory"]([self.root / "dist", self.root / "staging"])
        return REPORT["dependency_order"](["ufs_mediatek_dbg", "phy_mtk_ufs"], modules, MAGIC)

    def test_transitive_dependencies_across_dist_and_staging(self):
        self.module("dist", "ufs-mediatek-dbg.ko", "ufs_mediatek_mod")
        self.module("dist", "ufs-mediatek-mod.ko", "ufshcd_core,phy_mtk_ufs")
        self.module("staging", "phy-mtk-ufs.ko")
        self.module("staging", "ufshcd-core.ko")
        order, errors = self.dependency_order()
        self.assertEqual(errors, [])
        self.assertEqual(order, ["phy_mtk_ufs", "ufshcd_core", "ufs_mediatek_mod", "ufs_mediatek_dbg"])
        mods = REPORT["inventory"]([self.root])
        stock = ["ufs-mediatek-dbg.ko", "phy-mtk-ufs.ko", "ufs-mediatek-mod.ko"]
        missing, inversions = REPORT["compare_load_order"](stock, order, mods, MAGIC)
        self.assertEqual(missing, ["ufshcd_core"])
        self.assertEqual(inversions, ["ufs_mediatek_dbg before ufs_mediatek_mod"])

    def test_reports_missing_dependency_and_incompatible_vermagic(self):
        self.module("dist", "ufs-mediatek-dbg.ko", "ufs_mediatek_mod")
        self.module("dist", "ufs-mediatek-mod.ko", "ufshcd_core")
        self.module("staging", "phy-mtk-ufs.ko", magic=MAGIC.replace(" preempt", ""))
        _, errors = self.dependency_order()
        self.assertIn("UFS: phy_mtk_ufs: different vermagic", errors)
        self.assertIn("ufs_mediatek_mod: ufshcd_core: missing from build outputs", errors)

    def test_rejects_cycles_and_conflicting_copies(self):
        self.module("dist", "ufs-mediatek-dbg.ko", "phy_mtk_ufs")
        self.module("dist", "phy-mtk-ufs.ko", "ufs_mediatek_dbg")
        _, errors = self.dependency_order()
        self.assertTrue(any("dependency cycle" in error for error in errors))
        self.module("staging", "phy-mtk-ufs.ko")
        _, errors = self.dependency_order()
        self.assertIn("phy_mtk_ufs: built copies disagree on dependencies", errors)


if __name__ == "__main__":
    unittest.main()
