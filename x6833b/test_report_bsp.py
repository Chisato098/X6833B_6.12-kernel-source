"""Exercise the BSP report with relocatable AArch64 ELF fixtures."""

import gzip
import runpy
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

from module_abi import (SIGNATURE, check_versions, kernel_certificate, parse_versions,
                        read_symvers, split_signature, verify_signatures)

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

    def test_boot_filesystems_and_image(self):
        config = {f"CONFIG_{key}=y" for key in REPORT["BOOT_CONFIG"]}
        check = REPORT["check_boot_config"]
        check(config)
        for option in ("EROFS_FS", "FS_ENCRYPTION_INLINE_CRYPT", "SCSI_UFS_CRYPTO", "F2FS_FS_COMPRESSION"):
            with self.assertRaisesRegex(ValueError, option):
                check(config - {f"CONFIG_{option}=y"} | {f"CONFIG_{option}=m"})
        path = self.root / "Image.gz"
        release = MAGIC.split()[0]
        cert = b"test public certificate"
        path.write_bytes(gzip.compress(bytes(56) + b"ARM\x64" + f"Linux version {release} ".encode() + cert))
        check_image = REPORT["check_image"]
        check_image(path, release, cert)
        for bad_release, bad_cert in [(release + "x", cert), (release, b"other"), (release, b"")]:
            with self.assertRaises(ValueError):
                check_image(path, bad_release, bad_cert)

    def test_board_aliases_and_panel_extension(self):
        self.assertNotIn("panel-x6833b", REPORT["DEVELOPMENT_ROOTS"])
        names = set(map(REPORT["module_name"], REPORT["BOARD_ROOTS"]))
        self.assertEqual(names, REPORT["BOARD_COMPATIBLES"].keys())
        check = REPORT["check_board_bindings"]
        aliases = tuple("of:N*T*C" + s for s in REPORT["BOARD_COMPATIBLES"]["panel_x6833b"])
        panel = self.root / "panel-x6833b.ko"
        check([REPORT["Module"](panel, MAGIC, ("mtk_panel_ext",), aliases)])
        with self.assertRaisesRegex(ValueError, "missing DT alias"):
            check([REPORT["Module"](panel, MAGIC, ("mtk_panel_ext",), aliases[:-1])])
        with self.assertRaisesRegex(ValueError, "missing MediaTek"):
            check([REPORT["Module"](panel, MAGIC, (), aliases)])

    def test_hx_alias_and_firmware(self):
        touch = self.root / "x6833b-nvt.ko"
        aliases = ("of:N*T*Cinfinix,x6833b-nvt", "spi:x6833b-nvt")
        check = REPORT["check_board_bindings"]
        check([REPORT["Module"](touch, MAGIC, (), aliases, ("novatek_ts_fw.bin",))])
        with self.assertRaisesRegex(ValueError, "unexpected HX"):
            check([REPORT["Module"](touch, MAGIC, (), aliases, ("novatek_ts_fw_boe_6.bin",))])
        with self.assertRaisesRegex(ValueError, "unexpected HX"):
            check([REPORT["Module"](touch, MAGIC, (), aliases[:1], ("novatek_ts_fw.bin",))])

    def test_gki_base_selection(self):
        # Keep the USB consumers with their signed provider. The two shorter
        # module names below still come from the MediaTek build.
        paths = REPORT["signed_gki_paths"]()
        names = {Path(p).name for p in paths}
        self.assertEqual(len(names), len(paths))
        self.assertTrue({"cdc_ether.ko", "cdc_ncm.ko", "r8153_ecm.ko",
                         "wrapfd_kunit.ko", "ieee802154_6lowpan.ko"} <= names)
        self.assertFalse({"kunit.ko", "6lowpan.ko"} & names)
        base = (Path(__file__).resolve().parents[1] / "modules.bzl").read_text()
        for path in paths:
            self.assertIn(f'"{path}"', base)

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

    def test_socinfo_requires_the_ddk_variant_and_rejects_duplicates(self):
        self.module("staging", "mtk-socinfo.ko")
        self.module("dist", "mtk-socinfo.ko")
        path = self.root / "dist" / "mtk-socinfo.ko"
        with path.open("ab") as output:
            output.write(b"model-external-name\0")
        check = REPORT["check_mtk_socinfo"]
        check(REPORT["inventory"]([self.root / "dist"]), MAGIC)
        with self.assertRaisesRegex(ValueError, "model-external-name"):
            check(REPORT["inventory"]([self.root / "staging"]), MAGIC)
        with self.assertRaisesRegex(ValueError, "ambiguous modules"):
            check(REPORT["inventory"]([self.root]), MAGIC)

    def test_imports_both_version_formats(self):
        base = struct.pack("<Q56s", 42, b"module_layout")
        long_name = "x" * 70
        names = b"module_layout\0" + long_name.encode() + b"\0\0"
        crcs = struct.pack("<II", 42, 1234)
        for basic in (base, b""):
            self.assertEqual(parse_versions(basic, names, crcs),
                             {"module_layout": 42, long_name: 1234})
        for args in ((base[:-1], b"", b""), (base, names, crcs[:4]),
                     (base, names, struct.pack("<II", 43, 1234)), (b"", b"", b"")):
            with self.assertRaises(ValueError):
                parse_versions(*args)

    def test_versions_use_only_actual_providers(self):
        symvers = self.root / "Module.symvers"
        symvers.write_text("0x1234 module_layout vmlinux EXPORT_SYMBOL\n"
                           "0x5678 foo missing/provider EXPORT_SYMBOL_GPL\n")
        versions = read_symvers(symvers)
        self.assertNotIn("foo", versions)

        def build(name, extra, depends=()):
            path = self.root / f"{name}.ko"
            asm = '.section __versions,"a"\n.quad 0x1234\n.asciz "module_layout"\n.balign 64\n' + extra
            subprocess.run(["clang", "--target=aarch64-linux-gnu", "-x", "assembler", "-c", "-",
                            "-o", path], check=True, input=asm, text=True)
            return REPORT["Module"](path, MAGIC, depends)

        provider = build("source", '.section __kcrctab_gpl,"a"\n__crc_foo:\n.long 0x5678\n')
        use = '.quad 0x5678\n.asciz "foo"\n.balign 64\n.text\nbl foo\n'
        consumer = build("sink", use, ("source",))
        self.assertEqual(check_versions([provider, consumer], versions), (3, []))
        self.assertIn("no preceding provider", check_versions([consumer], versions)[1][0])
        undeclared = build("undeclared", use)
        self.assertIn("undeclared dependency", check_versions([provider, undeclared], versions)[1][0])
        mismatch = build("wrong", use.replace("0x5678", "0x7777"), ("source",))
        self.assertIn("needs 0x00007777", check_versions([provider, mismatch], versions)[1][0])
        unversioned = build("unversioned", '.text\nbl foo\n')
        self.assertIn("unversioned imports", check_versions([provider, unversioned], versions)[1][0])

    def test_kernel_signer_and_module_content(self):
        key, cert, der = (self.root / n for n in ("test.key", "test.pem", "test.x509"))
        subprocess.run(["openssl", "req", "-new", "-x509", "-newkey", "rsa:2048", "-nodes",
                        "-subj", "/CN=temporary BSP test/", "-days", "1", "-out", cert,
                        "-keyout", key], check=True, stderr=subprocess.PIPE)
        subprocess.run(["openssl", "x509", "-in", cert, "-outform", "DER", "-out", der], check=True)
        # Recreate only the public certificate layout of certs/system_certificates.S.
        vmlinux, system_map = self.root / "vmlinux", self.root / "System.map"
        asm = ('.section .rodata,"a"\n.globl system_certificate_list\nsystem_certificate_list:\n'
               f'.incbin "{der}"\ncert_end:\n.balign 8\n.globl module_cert_size\nmodule_cert_size:\n'
               '.quad cert_end - system_certificate_list\n')
        subprocess.run(["clang", "-nostdlib", "-static", "-Wl,-e,system_certificate_list",
                        "-x", "assembler", "-", "-o", vmlinux], input=asm, text=True, check=True)
        with system_map.open("wb") as out:
            subprocess.run(["nm", vmlinux], check=True, stdout=out)
        public = kernel_certificate(vmlinux, system_map)
        self.assertEqual(public, der.read_bytes())
        body = b"test module contents"
        sig = subprocess.run(["openssl", "cms", "-sign", "-binary", "-noattr", "-nocerts",
                              "-signer", cert, "-inkey", key, "-outform", "DER"],
                             input=body, check=True, stdout=subprocess.PIPE).stdout
        trailer = sig + struct.pack(">8sI", b"\0\0\2", len(sig)) + SIGNATURE
        module = self.root / "gki.ko"
        module.write_bytes(body + trailer)
        verify_signatures([module], public)
        module.write_bytes(body + b"different" + trailer)
        with self.assertRaises(ValueError):
            verify_signatures([module], public)
        for invalid in (body, body + SIGNATURE, trailer):
            with self.assertRaises(ValueError):
                split_signature(invalid)


if __name__ == "__main__":
    unittest.main()
