X6833B VPS migration checkpoint
==============================

Project state (2026-12-29)
--------------------------

* Source repository: Chisato098/X6833B_6.12-kernel-source, branch
  x6833b-oss-6.12. Board repository: Chisato098/X6833B_6.12-kernel-modules,
  same branch. Push only normal source commits; never force-push or publish
  binary dumps, credentials, signing keys or firmware in either repository.
* The original E3 phone pair is KNOWN FAILED on the owner's phone: tkv.ko
  returns ENODEV, first-stage init exits and panics at 1.586363 seconds.
* Targeted E3.1-TKVFix retest package: https://gofile.io/d/MqgQr6QO
  ZIP SHA256 c0cc307f320037b07f0e56738f575512f6bdcea92f172e4b42d107a9ad9e5e59.
  The owner reports a successful phone boot on 2026-12-29 (no new log capture).
  This is not full hardware/authentication validation. It preserves the NEW kernel,
  188 modules (182 automatic + six optional), OEM checks and rollback images.
  Only TKV, its CPIO hash manifest and the purpose label differ from original
  E3; all 187 other modules and the signed boot/kernel are byte-identical.
  There are 9,038 matching imported-symbol CRCs in the corrected closure.
* E3.1 evidence: 114 host tests, 18 DT/bootargs TKV cases with three insertions
  of each before/after module, 6/8/4-volume mount tests, normal/LK-shaped real
  startup negative tests, and independent module/image/package verification.
  The old E3 fatal TKV failure is reproduced under the same LK-shaped DT.
  A userspace DEBUG: substring false-positive in the log checker was corrected;
  the original, unmodified complete serial logs were strictly rechecked.
* Physical GUI/touch/USB/UFS/charging/OEM authentication still require tests.
  Never bypass guards, mix old/new image pairs or wipe data to diagnose this.

Continue the remaining stock ports
----------------------------------

The baseline remains 209 stock files / 199 load entries: 168 automatic stock
rows, six optional, three built-in, 15 HOLD and 17 unresolved. Module-file counts
include dependency providers and are not a claim of complete stock equivalence.

The authoritative local handoff is x6833b-lab/work/V3-CONTINUE.md. Preserve it,
all pinned inputs and the matching x6833b-v3b BSP. Lab commands run through
x6833b-lab/tool, which supplies LAB, SRC, tool paths and Python packages.

* stock-contracts-all-v1 indexes all 209 pinned stock modules, 14,600 functions
  and 455,656 relocations, with 32 remaining-module disassemblies. Indexing is
  NOT completed semantic review or a port. Dedicated synthetic ELF/inventory
  and provider CRC/GPL/namespace regression tests now pass (132 host tests total).
* SPMI request/controller fixes build in recovery-spmi-guards-v4 with real
  existing providers and 335 matching closure CRCs, 4453 RAM-MMIO checks x3.
  DT alias, global debug/routing state and lifecycle review
  remain; it is NOT staged and the inspected recovery DT has no SPMI host.
* META lifecycle/stock-alias/log corrections compile with 75 matching imports. QEMU
  callback tests cover inactive/failed/active dummy-USB probe/remove and work
  teardown/log ABI (1668 checks). Bootstrap and real controller/ADB ownership are still
  unresolved; the driver is explicitly held from autoload.
* AWINIC haptic_nv is a held GPL development port, not the full stock FF/stream
  interface. FS3001's RAM-loader repair builds with 88 matching imports and
  passes 1576 real-I2C-core/RAM checks x3. Streaming/real-firmware/full lifecycle
  gates remain. It is unresolved, not deployable.
  Do not promote either by filename or compile success.
* Pinned GPL references are retained separately. The Xiaomi emerald recursive
  repository index was TRUNCATED; its 26 selected files were individually
  Git-blob verified. Do not describe that repository index as complete.
* Additional selected references: seven closer-generation SPMI/META/binding
  files at that Xiaomi revision and 65 Transsion charging .c/.h files at pinned
  revision 701c96fc85841ce37b66dade93104088e3b037e5. All selected Git blobs and
  SHA256s verified; these are references, not completed ports. The explicit
  17-row task/gate list is x6833b/REMAINING-PORTS.rst.
* Third continuation: actual stock-sequence HVDCP20/TC30 voltage component
  (NOT two complete algorithms), genuine charger_class closure 51 matching
  imports; separate RAM supplier/fault/cancellation/SRCU-unregister fixture.
  GPUEB actual reserved-memory parser/getter repair passes 5083 RAM checks x3
  over 32 DT/fault cases, plus guard refusal; layout ASan/UBSan host test added.
  See power/supply/FASTCHARGE-PORTING.rst and gpueb/PORTING.rst for open gates.
  These new sources/tests are also newer than the deferred migration backup.

Lightweight backup and restore rules
-----------------------------------

The user selected a lightweight migration backup, not the full roughly 46 GiB
home directory. The migration archive must explicitly record its included and
excluded paths. Keep source and Git history, lab scripts/logs/checkpoints,
original inputs/references, final BSP/staging/candidates/releases, private project
state and an online SQLite snapshot of OpenCode sessions. Exclude the large
Kleaf/Bazel worktrees/caches/toolchains and redundant superseded build outputs.
Those excluded build tools/caches must be downloaded/prepared again if needed.

The archive contains sensitive boot data, receipts and a development signing
key: encrypt it, keep its decryption key separate, and transfer over SSH/SCP.
Do not put either the decrypted archive or the decryption key on GitHub. Never
delete the old VPS before decryption, manifest checks, Git state, session state
and relevant module/image hashes have been verified on the new VPS.

Use the same /home/opek paths on the new VPS when possible. Existing prepared
kernel outputs and lab scripts refer to these paths. A different username/base
directory requires explicit path repair; do not silently use mismatched build
outputs or disable symbol-version checks. OpenCode's SQLite database must be
restored while the new VPS's OpenCode service is stopped, using that version's
documented service command. Do not copy stale service sockets, locks or service
registration files from the old host. Reauthenticate GitHub/OpenCode providers
on the new VPS if the backed-up credentials are expired.
