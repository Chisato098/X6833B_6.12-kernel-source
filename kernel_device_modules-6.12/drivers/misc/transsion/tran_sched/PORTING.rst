.. SPDX-License-Identifier: GPL-2.0-only

X6833B fair.ko -- scene scheduling on 6.12
==========================================

The TEST12 vendor_dlkm trial loads this implementation through modules.load.
It uses 6.12 task, credential, PID, procfs, scheduling, affinity and vendor-hook
APIs. Hardware validation on the X6833B is pending.

Reverse-engineering input
------------------------

Owner-provided stock recovery module, unchanged SHA256:
179956ccf01f8d02cd3b752eb4339b43a99dc0960ba297e84ba1c4a9527e1af3.
Its arm64 ELF symbols, relocations, object sizes, literals and instructions were
reviewed directly. The newer GPL MediaTek sched/fair.c is a different scheduler,
not the source of this small Transsion scene module.

Stock instruction evidence (offsets refer only to that pinned .text):

* Six function exports plus three data exports: global_scene, global_uid,
  key_task_list, is_cold_launch_key_task, is_animation_scene,
  is_animation_key_task, select_key_tasks_ux_cpu, tran_animation_key_task,
  tran_select_task_rq_fair. The 80-byte key array is four comm[16]/pid records.
* is_cold_launch_key_task at0x2c0 checks scene1, credential UID and cached PID
  or comm. select_key_tasks_ux_cpu at0x57c maps the four comm slots to CPU7/6/5/4
  and refuses an offline CPU. The select-task export uses the cold-launch gate.
* tran_animation_key_task at0x3f8 identifies the stock launcher comm strings
  ion.XOSLauncher, sion.hilauncher, auncher.upgrade and its RenderThread, plus
  surfaceflinger/RenderEngine. is_animation_scene at0x630 accepts scenes2..6.
* proc_scene_write at0x11a4 requests low-priority FIFO for launcher UI/render
  in scenes2/3/6, binds those toCPU7 and SurfaceFlinger/RenderEngine toCPU6.
  Scene0 clears key/UID state and undoes policy/affinity. UID and key controls
  reside in /proc/tran_sched together with scene. Number reads use uid=%d and
  scene=%d; key reads retain the space/name/newline output format.
* The stock init registers ONLY android_rvh_try_to_wake_up for task discovery.
  The CPU-selection callback is an export, not a separately registered hook.
  No other supplied stock .ko imports these nine names. Do not invent a second
  hook registration or claim CPU-selection integration inside this kernel.

Deliberate 6.12 safety adaptations
---------------------------------

* Use task/credential/PID APIs and stable references, not raw 5.10 offsets or
  numeric PID reuse. Discover render threads on their real wakeups instead of an
  unlocked traversal of legacy sibling lists. One spinlock serializes private
  task identities and key data. Sleeping control transactions have a mutex.
* Reject CPUs outside active topology and the task's allowed mask. Do not widen
  cpusets or treat a failed affinity operation as success. Save original policy,
  nice/reset-on-fork and allowed mask before changing them; restore owned state
  rather than forcing the stock fallback SCHED_NORMAL/nice-10/all-CPU mask.
  Existing RT/deadline policies are not demoted to guessed values.
* Preserve errors and retain restoration ownership on a failed rollback. Do not
  overwrite a later policy/affinity change when it no longer matches our state.
  Further concurrent administrator/cpuset-change and supplier-fault testing is
  still required; the equality check is not a universal scheduling lease API.
* Parse complete bounded writes. Reject embedded NUL, integer overflow, trailing
  numeric garbage, >4 names, >15-byte comms and duplicates without partially
  publishing a table. UID changes invalidate cached PID identities, not names.
  Scene0 clears both. No unsafe stock truncated memcpy/overlapping snprintf.
* Keep proc names and modes, but require CAP_SYS_NICE in the initial user
  namespace for state-changing writes. Android service capabilities/SELinux
  still require review; world-writable scheduler policy is not preserved.
* Restricted vendor hooks explicitly have NO unregister API in this 6.12 tree.
  Register the stock discovery hook last; no operation after registration can
  fail. Provide no module_exit, so ordinary unloading is refused. This avoids
  the stock cleanup's dangling scheduler callback. Do not force unload.

Build and runtime evidence
-------------------------

The TEST12 build has 44 matching imports and nine exports. The separate
tran-sched-probe module consumes the exports in a marked QEMU guest. Run
x6833b/dlkm/board_guest.py with --mode policy to exercise the production
driver alongside the other scheduler, reclaim and slab modules.

The user thread test pins both tasks to CPU0 until the render thread actually
blocks. A condition-variable signal alone can arrive while the waiter is still
runnable. In that case try_to_wake_up can legitimately skip the discovery hook.
The test restores both original masks before applying the first scene.

Two fresh eight-CPU guests passed 211 client checks each, including proc copy
faults, UID/name/PID checks, all four CPU choices, invalid writes and denied
unprivileged controls. The real hook discovered both launcher/RenderThread and
surfaceflinger/RenderEngine. Scenes 2, 3 and 6 selected CPU7 and CPU6 respectively;
only the launcher pair received FIFO. The test also changes worker affinity,
exits a worker during a boost and checks the next scene after release. The
kernel rejects ordinary removal of the restricted-hook owner.

The migrated system libdw cannot process this compiler's DWARF reliably. The
successful build uses UNCHANGED kernel gendwarfksyms objects relinked to the
already pinned Android kernel-build-tools libdw/libelf with LLVM's host linker.
It retains the original DWARF5/Zstd, CFI, sanitizers and symbol-version checks;
no kernel config or generator logic is changed. See the lab host-tool manifest.

Remaining before deployment
----------------------------

Init/proc-allocation failures, concurrent role replacement during a scene write,
scheduler/affinity operation faults, cpuset/hotplug races,
Android service/SELinux permission compatibility, and physical policy behavior
need more coverage. The CPU-selection export has no in-tree production consumer.
