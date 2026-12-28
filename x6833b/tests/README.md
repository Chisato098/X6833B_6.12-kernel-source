# Disposable-guest tests

Do not insert `tranlog-test.ko` on a phone. It generates synthetic telemetry,
sets a synthetic TID's consent state, and registers test-only NV watch entries.
It is intentionally absent from the production Kleaf targets and load lists.

`tranlog-test.c` imports all 28 X6833B tranlog exports. Build it against the same
prepared BSP output and toolchain as `transsion_tranlog.ko`, passing the provider's
`Module.symvers` using `KBUILD_EXTRA_SYMBOLS`. `Kbuild` supplies the private header.
Build `tranlog-client.c` as a static AArch64 executable with a Linux libc sysroot.

The RAM-only QEMU guest needs the matching Image, both modules, the client at
`/tranlog-client`, Android toolbox/toybox, and text module metadata under
`/vendor/lib/modules`. Run `tranlog-test.sh`. Success is `TRANLOG result=0` with
three `TRANLOG client=0` records and no kernel warnings, panic or symbol errors.
The test covers record boundaries and FIFO capacity, two-iovec writes, read/poll,
copy faults, binary event fields, NV range validation, synchronous notifiers,
configuration, TID lists/consent, denial to app/shell UIDs and three reloads.

`read-ahead-test.sh` needs a disposable ext4 image at `/ra.ext4`, containing
`small` (16 KiB), `medium` (256 KiB), and `large` (4 MiB), with checksums at
`/ra.sha256`. Supply loop2 (7:16 when `loop.max_part=7`), an empty `/data` directory,
and the matching `read_ahead.ko`. The script mounts that RAM-backed image read-only,
checks both hook counters and file hashes, and reloads the module three times.
Success is `RA result=0`; read-only sysfs writes must be rejected.

Pure host tests require Python 3.10+, pyelftools, OpenSSL, clang and a C compiler:

```sh
python3 -B -m unittest discover -s x6833b -p 'test_*.py'
```
