FourSemi FS3001 incremental port -- NOT a deployable driver yet
============================================================

Source provenance
-----------------

The five .c/.h files originate from the GPL kernel source repository
https://github.com/MiCode/Xiaomi_Kernel_OpenSource at commit
b183d9cceaeb4329781b597e4b520ea6a2687c7a, directory
drivers/input/fs3xxx_haptic_31. The original driver declares MODULE_LICENSE("GPL").
No firmware, recordings, keys or binary modules were imported. The lab keeps the
unaltered reference, Git-blob checks and SHA-256 manifest separately. Its recursive
repository index was truncated; only the explicitly selected source files were
downloaded and individually verified.

Current changes
---------------

* Canonicalize imported CRLF source to LF in Git and remove trailing whitespace;
  the separately pinned reference files remain byte-unchanged.
* Add explicit GPIO and pinctrl consumer headers.
* Use the Linux 6.12 one-argument I2C probe and void remove callbacks.
* Let devres release managed GPIOs; devm_gpio_free no longer exists in 6.12.
* Preserve firmware uevents using request_firmware_nowait's boolean argument.

These are initial kernel API adaptations, NOT evidence of stock compatibility.
There is deliberately no production Kconfig, DDK target or load-list entry.
Build only as an isolated composite: fs3xxx_haptic-y = fshaptic.o fshaptic3001.o.

Outstanding gates
-----------------

* Compare the stock 123-function contract, register/DT parameters, calibration,
  LED and force-feedback interfaces against this different vendor edition.
* Stock includes the proc/mmap streaming interface; this reference's FS_HAPSTREAM
  is disabled. Do not claim coverage by silently omitting that interface.
* Review pinctrl versus managed GPIO operation on the MediaTek board.
* Fix probe failure, input, IRQ, timer, workqueue and firmware callback lifetime
  ordering. The inherited implementation does not yet safely unwind all paths.
* Validate short/malformed firmware before indexing it; bound RAM transfers and
  propagate I2C failures. No firmware was reconstructed or fabricated.
* Test using guarded RAM-only providers before any physical haptic test. A
  hardware-free module insertion would not test a successful device probe.

Keep the stock row unresolved until an implementation and appropriate evidence
justify a held candidate. Never autoload this source as it stands.
