# Infinix X6833B Linux 6.12 development port

This branch starts at `RapStuff/android_kernel_tecno_mt6789@53dbd6ba4b2c635a96ecb40e736e121e31a0d14b` (Linux 6.12.121). The X6833B device data was read from slot `_a` on V908, Android 14, MT6789. Raw images, the running device tree, and vendor binaries remain outside this repository.

| KJ7 reference | X6833B adaptation |
| --- | --- |
| `94114ef76746` (board DTBO) | `x6833b_dtbo.dts` targets the MT6789 6.12 base and adds the X6833B AW36515 I²C and pinctrl nodes. |
| `a67d2deac9f6` (fuel gauge) | `x6833b_gauge.dtsi` uses the profiles from the X6833B `vendor_boot` DTB, preserving the 6.12 gauge's binding and phandles. |
| `bd561bfbc3dd` (GKI fragment and board identification) | The development workflow uses `x6833b_ci.fragment` and sets `model-external-name` to `Infinix X6833B`. The workflow disables KernelSU and uses its own development configuration. |
| `d7a2f3f55dde` and `53dbd6ba4b2c` (KJ7 cameras) | The branch retains the KJ7 history. X6833B's sensor list, power sequences and EEPROM integration still need a device-specific port. |

## GitHub Actions

Changes to the build workflow or X6833B development files on `x6833b-6.12` trigger **X6833B Linux 6.12 development build** with the companion modules commit pinned in the workflow. To run it from the Actions tab, leave both inputs empty for a kernel and device-tree build or supply the companion repository's `owner/repo` and full commit SHA. A private companion repository requires an `X6833B_MODULES_TOKEN` Actions secret with read access to that repository.

The workflow uses Ubuntu 24.04 and LLVM 19. It builds the GKI-based development kernel and tests application of the board overlay to the MediaTek 6.12 base. With the companion repository, it also builds the AW36515 and its MediaTek flashlight core using the same kernel configuration and symbol versions. This development configuration leaves the BSP flashlight power-throttling integration disabled; that integration must be validated in the full board build. The workflow does not run the full MediaTek Kleaf BSP build or assemble Android boot images.

## Validation and remaining work

The **X6833B MediaTek 6.12 BSP build** workflow follows the `mgk_64_k612` Kleaf `ack` path from the reference's `141100661c16` commit. Run it from Actions or by pushing changes to the BSP build files. It uses a separate X6833B fragment, the pinned AOSP workspace, and the Transsion MT6789 BSP baseline. For X6833B, the mixed target uses the 6.12.121 base kernel's KMI symbol lists plus the existing MediaTek list. For the GKI modules identified by the KMI errors in run `51804134815`, it selects the base kernel copies in the staging archive. KMI symbol checks stay enabled. The workflow scans that archive and the MediaTek dist for ARM64 modules, then checks UFS hard dependencies and compares load order and coverage against the three V908 lists in `x6833b/stock/`. Symbol versions and runtime compatibility still require separate validation. The BSP workflow keeps the development build's modules separate and does not produce flashable images.

The stock module lists contain names and order only: 169 from the normal boot list, 199 from recovery, and 178 from `vendor_dlkm`. On the inspected phone, `super` and `userdata` are UFS partitions behind the `11270000.ufshci` controller. The 6.12 DTB preserves the stock UFS register range, interrupt, clock and reset connections, and VEMC regulator limits. The X6833B overlay keeps VEMC always on and disables the internal MMC host (`mmc0`), matching the live V908 device tree. The SD host (`mmc1`) stays enabled. UFS enumeration has yet to be tested on the device.

`x6833b/check-dt.sh OUTPUT_DIR [STOCK_BASE_DTB [STOCK_RUNNING_DTB]]` compiles the DTB and DTBO and checks the merged device tree. Pass the extracted X6833B stock DTB to also verify the generated gauge source and UFS bindings against V908. Pass the DTB from the running phone to also check the storage hosts against the live configuration.

The X6833B peripherals below still need integration and hardware validation. A successful workflow run produces development artifacts; they are unsuitable for flashing to either slot.

| Peripheral | V908 evidence and 6.12 status |
| --- | --- |
| Display | The active panel is the 1080 × 2460 NT36672E HX/HX variant. Stock also ships the ILI7807S TXD/BOE variant. The BSP has other NT36672E panels; the X6833B init commands, timings and bias wiring still need a matching driver. |
| Touch | The running phone binds `spi1.0` to `NVT-ts` from `transsion_touch.ko`. The stock SPI node uses `novatek,NVT-ts-spi` and `tchip,ilitek`. The BSP has Kleaf targets for the GT9886 and GT9896S stock variants. Those targets do not cover the active Novatek controller. |
| NFC | The stock `nfc_i2c.ko` binds `nxp,pn544` on I²C at `0x28`. The KJ7 ST21 driver is for a different chip. Linux has NXP drivers, but integration still requires checking the Android HAL interface as well as the DT binding. |
| Charging | V908 binds primary and secondary SC8548 chips on separate I²C buses and uses an RT9471 behind a `richtek,swchg` node. The BSP SC8548 driver matches the standalone variant and reads `sc8548,intr`; V908 also uses `sc,sc8548-secondary` and `sc8548,intr-gpios`. Mainline RT9471 uses `richtek,rt9471` with a different binding. Leave these devices and fast-charge policy unchanged until the role, IRQ, and charger-class integration are verified. The stock `hvdcp20` and `tc30` fixups have no target in the 6.12 base. |
| Camera | The V908 overlay names `hi1631q_mipi_rawi` and `hi1634q_mipi_raw` for a camera slot. Sensor selection, power and EEPROM must be checked for all slots before using the 6.12 BSP with the stock camera HAL. |

The boot and recovery load lists also need dependency and runtime checks before preparing Android boot images.
