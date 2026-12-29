X6833B expanded-key candidate -- experimental, not staged
========================================================

Owner-supplied tran_expand_key.ko SHA256:
f53e3d55f69fba84b9c727e1812492c68697124c5d549a816247c06b1d7f0bb2.
The six exports are implemented, not substituted with ordinary key input:

* tran_manual_hang_init is idempotent, with one initialized timer/work lifetime.
* manual_hang_process receives volume keycode/press state; the mt6983 entry maps
  event0x31/0x34 to volume-down press/release, as stock .text+0x388 does.
* The .text+0x3ec gesture holds both volume keys for10s, releases both within6s,
  then presses volume-up three times within5s with volume-down released.
* lpr_trigger_mt6366 maps0x30/0x32 and mt6363 maps0x30/0x33 to power press/release.
  lpr_work queues the same real power worker, without resetting its deadline.
* The long-press path syncs after5s, verifies the actual PMIC active-low debounce
  at7.5s, syncs again, waits200ms and checks the key again before kernel_restart.
  Supplier read errors do not become a held key. Release/repress invalidates the
  previous generation; no worker sleeps while holding the event spinlock.

Cloud IDs1003000004/hang_cloud_enable and1003000002/lpr_cloud_enable retain the
stock ``false`` behavior: suppress the manual gesture, or select hardware-only
8s reset. Otherwise software long-press uses11s hardware backup. The PMIC
duration operations are corroborated by the supplied mtk-pmic-keys.ko functions
at.text+0x158/+0x1d4: only duration bits change, values0/1, respectively.
Cloud notifications use the actual ported tranlog API, free returned strings
and never call a sleeping cloud API from input/IRQ context.

The old monitor_hang.ko manual_hang_detect_thread ultimately calls
mrdump_common_die(AEE_REBOOT_MODE_HANG_DETECT,...). This candidate uses that
genuine matching provider after SysRq blocked/all-task dumps, rather than
transplanting its private waitqueue, buffer, task offsets or unrestricted FIFO99
thread. Exact old monitor dump coordination/recording is not yet reproduced.

Only a new ``transsion,x6833b-expand-key`` node with
``transsion,experimental-port`` may bind. It must reference the already-bound
PMIC key device through ``mediatek,pmic-keys`` and the keypad through
``mediatek,keypad``. Only mt6366/mt6363 register layouts are accepted. A managed
supplier link and references protect the real parent regmap; no second PMIC
input driver is registered. The input handler opens only the referenced devices.
No production DT, Makefile, Kleaf target, phone stage or kernel is changed.

Safety differences include ignoring autorepeat/duplicate presses, edge-counted
taps, absolute timer deadlines, bounded state transitions, a physical reread
before restart, notifier removal and synchronous timer/work draining. Removal
restores saved PMIC duration bits and reports a restoration failure.

Batch-v4 builds all six exports, with260 matching imported CRCs including the
genuine tranlog/mrdump provider closure. Current-source/output hash readback
passed; no new kernel runtime tests were started.

Compilation is not runtime validation. Combined inert-provider tests must
replace BOTH destructive sinks and the PMIC with RAM providers before any
gesture is exercised. Full DT/input supplier matching, cloud/unplug races,
monitor coordination, suspend and fault/restore behavior remain gates. This
module must never be loaded on a phone merely to try a fixture or test gesture.
