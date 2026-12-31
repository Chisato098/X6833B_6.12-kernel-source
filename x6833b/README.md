# Infinix X6833B Linux 6.12 development port

See [the TEST15 display trial](dlkm/README.md#test15-display-trial) for the
paired raw images, SHA-256 values, OrangeFox diagnostics and rollback. The
last confirmed animation was on TEST10. A usable Android screen still needs
confirmation on a phone.

This branch starts at `RapStuff/android_kernel_tecno_mt6789@53dbd6ba4b2c635a96ecb40e736e121e31a0d14b` (Linux 6.12.121). The X6833B device data was read from slot `_a` on V908, Android 14, MT6789. Raw images, the running device tree, and vendor binaries remain outside this repository.

| KJ7 reference | X6833B adaptation |
| --- | --- |
| `94114ef76746` (board DTBO) | `x6833b_dtbo.dts` targets the MT6789 6.12 base and adds the X6833B AW36515 I²C and pinctrl nodes. |
| `a67d2deac9f6` (fuel gauge) | `x6833b_gauge.dtsi` uses the profiles from the X6833B `vendor_boot` DTB, preserving the 6.12 gauge's binding and phandles. The generator emits lowercase, hyphenated properties so they replace the MT6789 defaults that the 6.12 driver reads first. `check-dt.sh` verifies the effective values against stock when given the original DTB. The profile update leaves module loading and charging policy unchanged. |
| `bd561bfbc3dd` (GKI fragment and board identification) | The development workflow uses `x6833b_ci.fragment` and sets `model-external-name` to `Infinix X6833B`. The workflow disables KernelSU and uses its own development configuration. |
| `d7a2f3f55dde` and `53dbd6ba4b2c` (KJ7 cameras) | The branch retains the KJ7 history. X6833B's sensor list, power sequences and EEPROM integration still need a device-specific port. |

## GitHub Actions

Both push workflows use the full commit in [`board-modules.rev`](board-modules.rev) from [Chisato098/X6833B_6.12-kernel-modules](https://github.com/Chisato098/X6833B_6.12-kernel-modules). `rs4/x6833b-board.sh` exports the selected source directories into the Kleaf workspace. Set `X6833B_MODULES_SOURCE` to a local Git checkout for offline export. The BSP workflow runs the companion HX protocol test on synthetic frames before Kleaf. The board DDK labels apply only to `x6833b_mt6789_overlay.config`.

**X6833B Linux 6.12 development build** uses Ubuntu 24.04 and LLVM 19. It builds the development kernel, applies the board overlay to the MediaTek 6.12 base, and builds `flashlight.ko`, `flashlights-aw36515.ko` and `nfc_i2c.ko`. For the pinned revision it verifies the three module signatures and matches imported symbol versions against the same build's kernel and modules. The development configuration disables BSP flashlight power throttling. To run manually, leave both inputs empty for kernel and DT only, or supply a repository `owner/name` and full commit SHA. Private checkouts require an `X6833B_MODULES_TOKEN` Actions secret with read access.

## Validation and remaining work

**X6833B MediaTek 6.12 BSP build** follows the `mgk_64_k612` Kleaf `ack` path from reference commit `141100661c16`. Run it from Actions or by pushing changes to the BSP build files. It uses a separate X6833B fragment, the pinned AOSP workspace and the Transsion MT6789 BSP baseline. The mixed target uses the 6.12.121 base kernel's KMI symbol lists plus the MediaTek list. KMI checks stay enabled. The staging archive selects signed base copies for 13 GKI modules, including the USB consumers of `cdc_ether`. The Kleaf compatibility patch compares entire filenames so `kunit.ko` and `6lowpan.ko` overrides preserve the signed `wrapfd_kunit.ko` and `ieee802154_6lowpan.ko` copies (run `51818178067`).

`report-bsp.py --bundle` checks the ARM64 image, release, built-in storage options, and the 13 signatures against the public module certificate in `vmlinux`. Both workflows check the kernel image and its embedded certificate. The built-in options cover V908 UFS, EROFS for the system and vendor partitions, ext4 for metadata and compressed F2FS with inline encryption for userdata. The BSP check verifies full vermagic, dependency order and imported symbol CRCs for the UFS stack, its DT providers and the board drivers. A successful check produces `x6833b-6.12-bsp-offline` containing the kernel, matching modules, DT files, dependency orders, and coverage reports. The `*.candidates` lists compare names against V908; they are unsuitable as `modules.load`. A failed check can leave **unverified** inputs in the separate `x6833b-6.12-bsp-report` artifact. Keep development and 5.10 binaries out of the BSP.

The stock module lists contain names and order only: 169 from the normal boot list, 199 from recovery, and 178 from `vendor_dlkm`. On the inspected phone, `super` and `userdata` are UFS partitions behind the `11270000.ufshci` controller. The 6.12 DTB preserves the stock UFS register range, interrupt, clock and reset connections, and VEMC regulator limits. The X6833B overlay keeps VEMC always on and disables the internal MMC host (`mmc0`), matching the live V908 device tree. The SD controller at `11240000.mmc` uses active-high GPIO7 for card detection, matching both the stock base and running 115SP08 trees. `check-dt.sh` checks the controller phandle and polarity after the board overlay is applied. A separate recovery build with this polarity enumerated UFS and mounted both `/metadata` and the microSD partition on the phone.

`x6833b/check-dt.sh OUTPUT_DIR [STOCK_BASE_DTB [STOCK_RUNNING_DTB]]` compiles the DTB and DTBO and checks the merged device tree. Pass the extracted raw X6833B stock DTB to verify the gauge source, UFS resets, PMIC interrupt and regulator bindings against V908. The running DTB also checks storage host selection, both panel variants, bias and backlight wiring, touch and NFC. `x6833b_peripherals.dtsi` keeps the untested peripheral nodes disabled.

### OrangeFox R12.0 on HiOS 16.3 Stable

The active [recovery-only bring-up](RECOVERY-BRINGUP.md) now stages 188 matching
6.12 modules (182 automatic, six optional), separately from E2's original
107-module recovery. All staged files load in RAM-only QEMU on their matching
kernel. E3 mount helpers remain experimental; there is **no new flashable E3**.

The [recovery tools](recovery/) rebuild the recovery fragment of a specific X6833B OrangeFox D `vendor_boot.img` for slot `_a`. The paired 6.12.121 `boot.img` is separate from the development BSP above. Keep both original images and a data backup off the phone. The kernel build does not run these tools.

E1 validates the active `system_a` and `vendor_a` dm-linear extents against the actual UFS `super` capacity and checks the loop device number assigned by the kernel. It retains the ROM checks, OEM authentication services and 107 recovery modules. The device owner confirmed that E1 displayed internal storage and opened files. Export to the host still needs verification.

E2 keeps the E1 storage path. The first-stage logical filesystem types follow the [X6833B V898 fstab](https://gitlab.com/rama-firmware-dumps/infinix/Infinix-X6833B_dump/-/blob/e958d153f0aab17f293ce6033ffafaaac52eacde/vendor/etc/fstab.mt6789), including ext4 for both DLKM partitions. V898 is an XOS 14 reference. The [OrangeFox partition manager](https://gitlab.com/OrangeFox/bootable/recovery/-/blob/2e5cd2b65c81d294f96995618f7a687f5348dd3b/partitionmanager.cpp) also needs entries in its primary fstab stream to populate Mount. After the startup checks pass, `fox-menu` supplies read-only entries for eligible volumes:

- Vendor uses `/vendor_root` so `/vendor` remains available to the recovery services. Vendor DLKM, ODM DLKM and allowlisted `tr_*` entries use verified live mappings and the detected filesystem type.
- `/metadata_ro` and `/persist_ro` are bind mounts. Unmounting them leaves the original OEM mounts in place. Cache (TranFS) uses `/tranfs` when its identity and filesystem match, preserving `/cache`.

The menu was tested in QEMU with synthetic partitions. Verify E2 on hardware, including OEM authentication and file access. Run `adb shell sh /cek` to see registered mounts and their current state.

The recovery exposes `/data` through a temporary snapshot with 256 MiB of RAM for changes. **Changes disappear on reboot.** Avoid installations, repairs, wipes and restores. Raw partition operations are outside the snapshot.

Build E2 from the original D image. For E1, use the same input and the tools at commit `eba6efa25d99`. From the repository root on Linux x86-64, use Python 3.10+, Android NDK r26c, LZ4 1.10.0 and avbtool 1.3.0:

```sh
export ANDROID_NDK_HOME=/path/to/android-ndk-r26c
out=$(mktemp -d)
sh x6833b/recovery/build.sh "$out"
python3 x6833b/recovery/repack.py /path/to/D/vendor_boot.img "$out" \
    "$out/vendor_boot.img" --avbtool /path/to/avbtool.py
sha256sum "$out/vendor_boot.img"
```

| Image | SHA-256 |
| --- | --- |
| Paired `boot.img` (unchanged) | `1453369addb1d701dfb27df0476840e66f1ac2bad412d39635fc922691ccc3d0` |
| D `vendor_boot.img` (required input) | `1d22bd51fbfe4cda1268dec35fe95a7a69031324181ec94824e68b508cb5c3fa` |
| E1 `vendor_boot.img` | `23cb71dc94cb318f30a2588fb5393d2803eb0c6c989e78b8b9c9dd7cb1060064` |
| E2 `vendor_boot.img` | `8cdfc76453fa739d43d8a6b52b13aea7acb58d313941f46f8ad89f73ae5adeaf` |

### MT6366 battery gauge in recovery

The MT6366 MFD exposes the MT6358 gauge, AUXADC, efuse and low-battery service interfaces. The RTC provides the `initialization` and `state-of-charge` cells. AUXADC needs the read-only efuse provider for calibration. The X6833B test order after the RTC is `nvmem-mt635x-efuse.ko`, `mt635x-auxadc.ko`, `pmic_lbat_service.ko`, `mt6358_battery.ko`, then `mtk_battery_manager.ko`. These BSP modules declare no additional firmware. The gauge depends on LBAT. MT6366 provides 12 gauge interrupts, including `BAT_OUT`; only request the optional `BAT_IN` when the gauge provides an IRQ.

The manager waits until the gauge has bound. A failed power supply registration stops the affected probe. In recovery boot mode 2, an initialized single gauge can report the first UI SOC even when no charger supply exists. RAM-backed PMIC tests on both 6.12 builds reported 1%, 43% and 100% for those simulated RTC values. The kernel algorithm can update PMIC and RTC state. Check actual readings and temperature on hardware. Android uses the vendor fuel-gauge daemon and requires separate verification of the netlink protocol, data layout, calibration and HALs. Charger policy is unchanged.

### Trustonic on X6833B

The stock base and running V908 and 115SP08 trees select `trustonic,real-drv = <1>` on `/soc/mobicore`. The X6833B overlay restores that cell and inherits the MT6789 GICv3 interrupt (SPI 115, rising edge). `check-dt.sh` verifies the cell width, value, interrupt and controller on the merged tree and supplied stock trees. The common MT6789 DTS stays unchanged.

Without the cell, the GPL-2.0 Kinibi 510 driver in `kernel_device_modules-6.12/drivers/tee/gud/510/MobiCoreDriver/main.c` returns success in dummy mode before registering either character device. With it, loading the driver can contact the OEM secure world. On the physical path `__mcp_get_version()` in `mcp.c` reads MCI from the secure-world response, then sets NWd from the local driver API in `public/mc_user.h`. The driver expects MCI 1.9 and reports NWd 9.0. Hardware validation also requires both Trustonic devices, a matching daemon and registry, and authenticated KeyMint and Gatekeeper operation. Do not combine this development DT with a recovery that can reformat secure storage or modify the persistent registry during testing. No daemon, firmware, module load order, fstab or authentication policy is supplied or changed by this binding.

### Transsion vendor interfaces

`atomic_info.ko` restores the six V908 F2FS statistics in `/proc/tran_atomicinfo/atomicinfo_show` and `atomicinfo_upload`. It uses `tran_rhi.ko` for the disk GC count, and the separate foreground counter in 6.12. It returns a zero sample when the caller's `/data` is unavailable or is not the F2FS mount root. This module only reports statistics. It does not mount partitions or participate in authentication. Its private F2FS structure access requires the exact kernel source and configuration used to build it.

`python3 x6833b/verify-candidates.py BUNDLE report.json` checks the dependency graph and symbol versions for each of the three stock inventories and the combined normal boot plus vendor_dlkm set. It selects legacy SWPM, LPM, GPU-frequency and CM providers for MT6789, checks the TFA9874 alternative codec and reports built-ins and remaining gaps separately. The report describes offline candidates only; do not copy it to `modules.load`. The TFA9874 target leaves the existing FourSemi wiring and firmware selection unchanged. Real audio and Android userspace compatibility still need device tests.

The [Android bring-up notes](ANDROID-BRINGUP.md) cover the complete 202-file vendor
inventory, split-stage module metadata, raw ext4 generation and the synthetic
Android-init tests. These remain offline engineering inputs, not a bootable ROM
or a flash package. The supplied read-only collector can capture the active
HiOS boot/DLKM inputs from an already-authorized OrangeFox session without
mounting, remounting or writing any phone partition.

`tnek.ko` provides the `/dev/tnek` event queue for the TNE vendor service. The source adapts the [GPL-2.0-only X6871 reconstruction](https://github.com/ramabondanp/alps-kernel_device_modules/tree/701c96fc85841ce37b66dade93104088e3b037e5/drivers/misc/transsion/tnek) to the X6833B V908 record: 1000 bytes, type at offset 32, PID at 40 and data at 44. In the HiOS 16.3 reference vendor, `vendor.tne@1.0-service` reads 1000 bytes and `libtnev.so` writes 1000. Only the six V908 exports are provided. There is no DT binding or firmware dependency. The module requires the vendor device permissions and SELinux policy. Synthetic QEMU tests cover the record layout, nine-entry FIFO, poll, blocking and non-blocking reads, and reload. Hardware testing with the active vendor is still required. The event queue is independent of Trustonic transport and user authentication.

`tran_common_class.ko` adapts the [GPL-2.0 X6837 power class](https://github.com/mt6789-transsion/android_kernel_devices_modules/tree/b04ff35de179f9f57a6c2a8d5a1fa2e380abae0d/drivers/power/supply) to the seven V908 exports. Registration creates the `name` and `tran_wd_cmd` attributes. The `water_detect` provider expected by `init.charger.rc` still needs a matching driver. The class alone creates no charger devices, binds no DT nodes and needs no firmware. Providers must unregister before freeing their data, and clients must release lookup references. QEMU tested sysfs, notifier delivery, failed writes and removal using a synthetic provider. Charger policy and physical water detection remain untested.

### Remaining hardware validation

The X6833B peripherals below still need integration and hardware validation. A successful workflow run produces development artifacts; they are unsuitable for flashing to either slot.

| Peripheral | V908 evidence and 6.12 status |
| --- | --- |
| Display | The active panel is the 1080 × 2460 NT36672E HX/HX variant. Stock also ships the ILI7807S TXD/BOE variant. The BSP builds panel-x6833b.ko using the V908 DSI sequences, three refresh rates per panel, MediaTek panel extension and an X6833B-specific bias driver at 0x3e. Both nodes stay disabled pending validation of power, brightness and suspend. The alternate panel still needs matching touch reset and resume support. |
| Touch | The running phone binds `spi1.0` to `NVT-ts` from `transsion_touch.ko`. The stock SPI node uses `novatek,NVT-ts-spi` and `tchip,ilitek`. The X6833B-only x6833b-nvt.ko target replaces NT36532 for the HX panel. The port verifies the original novatek_ts_fw.bin by SHA-256, checks the chip before loading SRAM and follows DRM panel state. It supports the V908 0x22 F1 format and deep sleep. Confirm trim ID, IRQ, contact ranges and resume on hardware before enabling. Keep the firmware local. |
| NFC | The companion NXP `nfc_i2c.ko` port uses `nxp,pn544` on I²C3 at `0x28`, V908 IRQ/VEN/download GPIOs 1/44/10, and the HAL's `/dev/pn553`. It supports the four ioctl numbers observed in V908, including `NFC_SET_RESET_READ_PENDING`. HAL operation and power cycling need hardware validation. |
| Charging | V908 binds primary and secondary SC8548 chips on separate I²C buses and uses an RT9471 behind a `richtek,swchg` node. The BSP SC8548 driver matches the standalone variant and reads `sc8548,intr`; V908 also uses `sc,sc8548-secondary` and `sc8548,intr-gpios`. Mainline RT9471 uses `richtek,rt9471` with a different binding. Leave these devices and fast-charge policy unchanged until the role, IRQ, and charger-class integration are verified. The stock `hvdcp20` and `tc30` fixups have no target in the 6.12 base. |
| Camera | The V908 overlay names `hi1631q_mipi_rawi` and `hi1634q_mipi_raw` for a camera slot. Sensor selection, power and EEPROM must be checked for all slots before using the 6.12 BSP with the stock camera HAL. |

The boot and recovery load lists also need dependency and runtime checks before preparing Android boot images.
