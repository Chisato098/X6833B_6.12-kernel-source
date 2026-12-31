# X6833B: `6.12.121-android16-fontain-prjkt` diagnostic kernel

Use only for local log collection on the unlocked X6833B with a working
bootloader rollback path. Keep the original `boot_a` backed up outside the
phone. Prefer a one-time boot if supported. The normal builds leave
`CONFIG_SECURITY_SELINUX_X6833B_PERMISSIVE` off. Enabling it removes SELinux
enforcement for the entire boot, including recovery. Keep the device offline,
avoid entering credentials and restore the original kernel promptly.

The kernel loads policy and audits denials. The diagnostic option keeps the
initial mode permissive even with `enforcing=1`. A valid write requesting
enforcement succeeds without changing the actual state, selinuxfs status page
or notifications. Android init treats a failed `security_setenforce()` as fatal.
`getenforce` reports the actual mode. This does not enable ADB, grant root,
start a log collector or change the device's SELinux policy files.

The earlier black-screen console contained 37 denials for the SurfaceFlinger
domain on `/proc/perfmgr/perf_ioctl` with `ioctlcmd=0x671d` and `permissive=0`.
That command number corresponds to `FPSGO_VSYNC_PERIOD` in the 6.12 headers.
It reports timing to the performance governor. This evidence does not establish
why the panel is black. Keep the two module images fixed for the comparison.

If Android ADB is already authorized, collect the following on the host while
Android is running:

```sh
adb shell uname -r
adb shell getenforce
adb shell getprop sys.boot_completed
adb logcat -b all -d -v threadtime > test18-logcat.txt
```

On the first return to OrangeFox run `sh /cek11` and photograph the report.
Save `/sys/fs/pstore/console-ramoops-0` before another reboot. With an
available recovery ADB connection, `adb pull /sys/fs/pstore/console-ramoops-0`
copies it to the host. Recovery `logcat` is a different boot.
For a count of matching AVCs from the previous boot, use:

```sh
grep -c 'ioctlcmd=0x671d .*scontext=u:r:surfaceflinger:.*permissive=1' /sys/fs/pstore/console-ramoops-0
```

The small console ring may have wrapped. A missing file or zero count is
inconclusive. `getenforce` in recovery only describes the current recovery boot.
Review logs locally before sharing them.

## Reproduce

Use the full TEST9 BSP bundle (including the original public DER certificate),
the Android 16 6.12 Kleaf prebuilts, and a dedicated output directory. The
build uses the GKI symbol lists, compiler, Rust, AutoFDO profile and module
versioning of the bundle. The source remains Linux 6.12.121. The diagnostic
recipe sets `KERNELRELEASE=6.12.121-android16-fontain-prjkt` for `uname -r` and
`/proc/sys/kernel/osrelease`. It uses a three-digit UTC day-of-year build
number to keep the version banner array length stable in the base BTF.
It compares all exports against `vmlinux.symvers`, then packaging verifies
the base BTF byte for byte. All 356 paired modules have symbol versions.
`kernel/module/version.c` already ignores the release prefix of vermagic for
versioned modules; no loader changes or module edits are needed.
Do not run `modules_install` or distribute the in-tree module outputs: the
certificate is public only. Keep the signed modules already on the phone.

```sh
D=$PWD/x6833b/dlkm
export SOURCE_DATE_EPOCH=1798709552
x6833b/build-permissive.sh "$BUNDLE" "$KLEAF" "$OUT/kernel"
python3 "$D/diagnostic_boot.py" "$BOOT9" "$OUT/kernel/arch/arm64/boot/Image.gz" \
    "$BUNDLE/vmlinux.symvers" "$TOOLS/bin/avbtool" "$DEV_RSA2048_KEY" "$OUT/diagnostic"
```

`BOOT9` must have SHA-256
`6dd012c5bab2d720396d93278cb63ffef2a9d050fe3e0b297245ba23ba66065b`.
Supply a local RSA-2048 development key kept outside the repository.
The boot v4 header changes only in its kernel size field. The OS version,
cmdline and compressed ramdisk are checked byte for byte. The AVB footer is
regenerated for the changed kernel with SHA256_RSA2048, rollback index 1
and flags 0. Local signature verification cannot establish OEM trust.
The unchanged TEST17 `vendor_boot` supplies the bootconfig and device tree.

## Diskless tests

`P` is the original paired TEST9 bundle with `Image`, `virt/lab.dtb` and
`tfa.bin`. `VB17` is the raw TEST17 vendor boot image. Supply the arm64
BusyBox used for the existing module tests. Use fresh log paths.

```sh
python3 "$D/selinux_guest.py" "$P/Image" "$VB17" "$P/virt/lab.dtb" \
    "$BUSYBOX" "$OUT/control.log" --control
python3 "$D/selinux_guest.py" "$OUT/diagnostic/Image" "$VB17" "$P/virt/lab.dtb" \
    "$BUSYBOX" "$OUT/permissive.log"
```

Both guests request `enforcing=1` on the QEMU command line. The control
must toggle 1 → 0 → 1. The diagnostic guest loads the TEST17 recovery policy,
calls the recovery Toybox `setenforce 1`, checks repeated writes and compares
`getenforce`, `enforce` and the status page. The policy load must advance the
policy counter. A denied operation must still generate a permissive AVC.
The recovery policy is a test input; it does not reproduce HiOS userspace.

For the TEST17/TEST16 `stock_guest.py` (both `--resolver` values) and
`drm_boot.py --display ... --orangefox ...` tests, keep the original boot
as the first argument and append this option:

```sh
--diagnostic "$OUT/diagnostic/boot.img" "$TFA/tools/fiptool/fiptool"
```

The tests verify the ramdisk against the original, attach the diagnostic
boot on the guest's read-only loop and use its kernel as the virtual TF-A
BL33. The QEMU firmware stays in the temporary test directory. For the
[V753 gralloc test](README.md#mali-userspace-on-the-g57-model), `gpu_guest.py`
also needs the reference boot path because it normally takes no boot image:

```sh
--gralloc --diagnostic "$BOOT9" "$OUT/diagnostic/boot.img" "$TFA/tools/fiptool/fiptool"
```

The GPU guest uses simulated Mali and display hardware. The TEST17
`fox-stage` checks `/e3-kernel.release` and stops at `kernel` when the release
changes. Both `fox-system` and `fox-vendor` check the release before the build
ID. Keep those checks in place. Restore the original boot before relying on
OrangeFox's data view. Do not wipe data or change vbmeta, partition sizes or
the active slot for this test.
