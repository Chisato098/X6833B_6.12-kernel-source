# X6833B TEST8 and TEST9 recovery rebuild

Rebuild the recovery vendor_boot for the 6.12.121 X6833B kernel from pinned local inputs. This tool never flashes a device or uploads files. Use Python 3, lz4, device-tree-compiler and Android avbtool. Keep the original images, firmware, module binaries and device logs outside Git.

```sh
python3 x6833b/recovery/test8/rebuild.py vendor_boot-6.12.img stock-0-0.dtb modules/ first_stage_ramdisk/fstab.mt6789 TEST8.img
```

Use the original 6.12 vendor_boot, the first stock DT overlay, a flat directory of the 21 changed or added modules after `llvm-strip --strip-debug`, and the TEST7 fstab. `inputs.json` pins their SHA256 hashes. The ordered `extra` entries preserve the original ramdisk layout. The tool checks the resulting SHA256 and AVB footer before writing a new file. AVB uses algorithm NONE, as in the original image. It does not provide an OEM signature.

* TEST5: RT9471 single-charger detection (500 mA, 4.2 V) and AW8622X clicks confirmed on the phone. Use ordinary 5 V USB only.
* TEST6: 17 candidates plus tran_fastcharge_voltage indexed. Only tran_expand_key and mtk_gpueb added to automatic loading among the 17. Joint QEMU loading does not demonstrate hardware compatibility.
* TEST7: first-stage fstab supplied separately by the device owner.
* TEST8: refresh the module manifest and pin the observed kernel and MMC build IDs. The original slot A, ROM, OEM service and protected data view checks remain in place. Mount and decryption on the device are unconfirmed. Do not format data if mounting fails.

The diagnostic scripts in this directory are included in the recovery image. Run `adb shell sh /test8-check.sh` for storage diagnostics. The TEST5 check generates two vibration pulses.

## TEST9: recovery confirmed stable on the X6833B

The device owner reported stable recovery with TEST9 on 2026-12-30. TEST8 remains the default for reproducibility. Use the same inputs with `--test9`:

```sh
python3 x6833b/recovery/test8/rebuild.py --test9 vendor_boot-6.12.img stock-0-0.dtb modules/ first_stage_ramdisk/fstab.mt6789 TEST9.img
```

On HiOS 16.3, Trustonic FSD2 reports `run: Start listening for request from STH2`. TEST9 accepts that message as well as the previous listener message. The service PID, TEE version, startup order, ROM checks and protected data view remain unchanged. The additional diagnostic script reports service checkpoint counts via `adb shell sh /test9-check.sh`.

TEST9 vendor_boot SHA256: `e431b3cdcef11b0bf2ca5ffd4a8811f368768e58456aa923f437bb449c1e421d`.
