# Recovery-only Linux 6.12 bring-up

This work takes priority over the Android vendor_dlkm port. **There is no new
flashable E3 release.** The working E1/E2 images and their paired kernel remain
unchanged. Do not put the expanded modules into E2: its original Image differs
from the v3b Image that these modules require.

## Reference and actual coverage

The user's [OrangeFox tree at 290e6b3ebd80](https://github.com/opek098/ofox_tree_X6833B/tree/290e6b3ebd80403e755e495288735e0bd30b6d40)
contains **209 recovery `.ko` files**, of which **199** occur in the recovery
load list. `stock/vendor_boot.recovery.extra` records the other ten filenames.
These are not the 202 Android vendor files. E2 contains a smaller 107-file set.

Current matching v3b recovery staging has **188 module files: 182 automatic and
6 optional**, including the dependency providers. All **9,037 imported-symbol
CRCs** match. Its 209 *stock rows* are classified separately:

| Stock-row status | Count |
| --- | ---: |
| Automatic candidate | 168 |
| Optional candidate | 6 |
| Built into the matching kernel | 3 |
| Held, not staged | 14 |
| Unresolved | 18 |

The [209-row matrix](RECOVERY-COVERAGE.md) lists the actual candidate, status,
export-name gaps and hold/missing reasons. Matching names or equal exports do
not establish equal data layouts, correct DT bindings or physical operation.
In particular, `mtk_chg_det` is now a built/tested **held candidate**, not an
enabled charging stack. The 188 staged files do not include held drivers.

No 5.10 binaries are modified or repackaged. No vermagic, CRC, signature, KMI,
OEM authentication, AVB or storage protections are weakened. Firmware, ROM
dumps, phone logs, private keys and upload credentials stay out of this repo.

## Reproduce staging and the ELF audit

Use Python 3.10+, pyelftools, LLVM tools and OpenSSL. `BUNDLE` is the unchanged
verified v3b bundle; `EXTRA` contains the latest separately compiled *held*
`mtk_chg_det.ko`. Both output directories/files must be new. An explicit DDK
target is in `drivers/power/supply/BUILD.bazel`; full Kleaf validation of that
target is pending. It is deliberately not in the product's automatic lists.

For fast iteration on this kernel-API-only driver and its disposable fixture,
reuse the existing *matching prepared* output instead of invoking a full Kleaf
build. The helper refuses unprepared/mismatched outputs, leaves dist/staging
alone and checks every imported CRC after compiling. Set the matching LLVM
toolchain on `PATH` (or pass `--llvm-bin`). Keep the fixture out of `EXTRA` for
any product staging, even though the current selector does not autoload it.

```sh
python3 x6833b/build-recovery-local.py PREPARED_KERNEL BUNDLE NEW_LOCAL_OUTPUT \
    kernel_device_modules-6.12/drivers/power/supply/mtk_chg_det.c \
    x6833b/tests/chg-det-test.c
```

```sh
python3 x6833b/stage-recovery.py BUNDLE NEW_STAGE --extra-modules EXTRA
python3 x6833b/audit-recovery.py STOCK_RECOVERY_MODULES BUNDLE \
    NEW_STAGE/recovery.json NEW_AUDIT.json --extra-modules EXTRA \
    --markdown NEW_COVERAGE.md
```

Staging validates the real matching kernel, module signatures, provider
conflicts, dependencies and ABI, then rechecks stripped modules and metadata.
`modules.load.recovery` contains only automatic entries. The six optional files
are packaged but not silently promoted into autoload. A held module pulled in
indirectly through a dependency is an error. `recovery.json` records output
hashes, original candidate hashes, kernel/config and the complete stock matrix.

The audit reads stock ELF imports, exports, dependencies, aliases and firmware
declarations without executing or changing stock code. Candidate hashes must
match the stage report. JSON retains full interface differences and each
candidate's provider order; the Markdown is only a readable summary.

## Completed RAM-only tests

- The exact staged `/lib/modules` bytes and generated metadata load on their
  matching v3b kernel: **182/182 automatic, then 6/6 optional**, four DMA heaps,
  zram LZ4, no unexpected symbol/version errors or kernel warnings. This is a
  module-loading test, not proof that hardware probes succeeded.
- `mtk_chg_det`: **322 cases per insertion, three reloads**, using real kernel
  IIO, regmap, power-supply, software-node and IRQ APIs backed by RAM. Tests
  exercise deferred suppliers, missing-IRQ unwind after notifier registration,
  voltage conversion/faults, actual threaded IRQ delivery on a chip requiring
  `IRQF_ONESHOT`, plug/unplug and failed PMIC reads without a false unplug.
  Notifier work and teardown are exercised; physical power-off charging is not.
- The three default E2 helpers rebuild byte-identically after the E3 compile-time
  opt-in changes. E2 behavior and the published images are not changed.
- E3 mount experiment: the real OrangeFox binary/ORS mounts and unmounts six
  volumes on a stock-like synthetic layout and eight on a mixed EROFS/ext4
  layout. Sentinel contents and read-only kernel mountinfo agree; the nested
  Persist alias works, OEM namespace paths remain intact, and all three auxiliary
  filesystem hashes stay unchanged. These mount tests deliberately use E2's
  original kernel/107-module baseline. They are **separate from** the 188-module
  v3b loading test, not a combined E3 boot or a physical authentication test.
- A newer, **combined QEMU-only** fixture now pairs the exact 188-module stage
  with its v3b Image and the E3 helpers. Stock-like, mixed EROFS/ext4 and absent-DLKM
  layouts pass **6/8/4 volumes**. Preflight checks every staged hash, all 182
  automatic drivers, zero optional autoloads, four heaps and zram LZ4. The real OrangeFox
  mount/unmount test then runs before the six optional drivers are loaded
  explicitly. The final set is 188 staged modules plus one test-only RAM display.
  This does not run the production ROM/crypto/OEM authentication path.

The driver preserves the stock voltage-conversion interface and error checking,
holds supplier references, unregisters notifiers, stops IRQ/work before devres
release, and avoids mistaking a failed register read for an unplug event. It
still needs PMIC/BC1.2, suspend, unplug-in-charging-mode and physical charger
validation before it can leave HOLD. Neither its test module nor synthetic
providers may be inserted on a phone.

## Experimental E3 mount namespace

`recovery/e3/` is an isolated experiment, **not** a production updater. It starts
the real OrangeFox process in a private mount namespace so the GUI can use
`/vendor`, `/metadata` and `/persist` without masking init's live OEM
HAL binaries or unmounting its protected metadata/persist paths. A detached
read-only mount clone is transferred with `open_tree`/`move_mount`; an ordinary
bind from a different namespace does not work.

OrangeFox's `Get_Root_Path`/partition-manager lookup truncates nested
`/mnt/vendor/persist` to `/mnt`, so that path cannot be the GUI's canonical
mountpoint. The experiment instead provides a namespace-local
`/mnt/vendor/persist -> /persist` alias for file access. A small private tmpfs
at `/mnt/vendor` prevents this symlink from changing init's directory entries.

Build with NDK r26c, independently from the E2 build:

```sh
ANDROID_NDK_HOME=/path/to/ndk sh x6833b/recovery/e3/build.sh NEW_HELPER_DIR
```

`test-stage.sh` and `test-report.sh` require synthetic QEMU partitions and a
test-only RAM display. They do not perform OEM authentication. A passing test
must register and exercise real volume entries, read their sentinel contents,
check kernel mountinfo, unmount them, keep OEM namespace paths intact and leave
the auxiliary filesystem hashes unchanged. A report testing zero volumes is
not success. The recovery process must enter its private namespace **before**
the OEM volumes are mounted; inherited duplicate mounts invalidate teardown.

Root-only `fox-mountns shell` inspects the GUI namespace; a normal ADB shell
still sees init's namespace. Default ADB/file-manager visibility, GUI/OEM mount
consistency, SELinux enforcement, the complete E1 data/crypto path, authentication
and physical storage regressions are **not validated**. No policy is relaxed to
make the experiment pass. Do not integrate or publish it as a fixed recovery yet.

## Next integration gates

1. Finish the remaining stock interfaces, or explicitly document real integrated
   replacements with source/DT/consumer evidence. Do not add empty modules to
   match 209 filenames. The 6.12 MMC host has internal tuning, for example, but
   that alone is not the stock standalone 18-export AutoK API.
2. Keep charging, alternate TEE, debug/bring-up and incompatible providers held.
   A module compiling/loading is not permission to enable its hardware policy.
3. Combine the expanded kernel/modules and tested mount design only in a new
   candidate. Preserve actual device-tree bindings and all ROM/authentication
   checks; test recovery startup, storage and OEM transport on that exact pair.
4. Require read-only hardware diagnostics before declaring the user's mount
   issue fixed. Keep E1/E2 rollback; no install/repair/wipe/format/restore or RW
   diagnosis. The current userdata view has only 256 MiB of volatile RAM changes.

## Combined fixture, not a phone image

```sh
python3 x6833b/recovery/e3/combined.py E2_RECOVERY.cpio VERIFIED_STAGE E3_HELPERS NEW_FIXTURE
```

The builder requires the pinned, unmodified E2 CPIO (SHA-256
`f7df5f1818904157bae4463fc4b2af1c5bbbc137b53023f7d9470705022cc2aa`). It
rechecks stage hashes, module versions/dependencies/signatures, HOLD exclusions,
automatic/optional separation and the paired Image/release. It replaces only
`lib/modules` files, `fox-menu` and the recovery service executable, and adds the
namespace helper plus test manifests. **4,028 original non-module entries remain
byte-identical**, including OEM binaries, storage/ROM checks, fstab and policy.
It emits a plain `recovery.cpio`, decompressed matching `Image` and `fixture.json`;
there is no boot header, DTB, AVB change or flashable output. Independent rebuilds
of all three files are byte-identical.

`combined-prepare.sh` runs only with a QEMU model and no physical disk, before the
synthetic display/partition setup. `combined-report.sh` calls the real ORS test,
checks the exact loaded module set, and explicitly loads optional modules only
after the GUI test. Supply the independently built `tests/fox-testfb.c` fixture
to the disposable guest, **never to recovery staging**. The display driver also
refuses a non-QEMU model before allocating/registering anything; a negative
QEMU run with a deliberately wrong model returns `-ENODEV` with no device/module
left behind.

Validate the complete serial report independently, not just its last line:

```sh
python3 x6833b/recovery/e3/check_log.py SERIAL_LOG NEW_FIXTURE/fixture.json stock
# use mixed or absent for those synthetic layouts
```

The checker requires exact phases/counts, the layout's exact set of volume
sentinels, read-only kernel mountinfo (`norecovery` for ext4) and successful
unmount reports, and rejects partial/zero-volume success, duplicate markers,
out-of-order phases, nonzero results, kernel warnings and symbol failures. A passing
fixture is still **not** a production E3 startup, enforcing-SELinux test,
default-ADB visibility test, physical storage test or OEM authentication proof.
