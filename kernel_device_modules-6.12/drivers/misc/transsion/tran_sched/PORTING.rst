X6833B fair.ko -- stock-contract implementation candidate for 6.12
=================================================================

This is an isolated implementation candidate, NOT an automatic phone-stage
entry or a claim that all 17 remaining modules are finished. It uses genuine
6.12 task, credential, PID, procfs, scheduling, affinity and vendor-hook APIs.
No 5.10 task_struct offsets, CRC edits, empty hooks or binary module patches.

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

The actual fair.ko builds against the unchanged v3b 6.12 kernel:43 matching
imports. A separate marked export-consumer module brings the closure to62.
All nine exports are consumed with their real types. The host parser test runs
the actual shared headers with ASan/UBSan; the full host suite has140 tests.

The actual product module, unmodified restricted discovery hook and real user
launcher/render threads pass131 client checks in each of three fresh eight-CPU
QEMU boots (matrix-v2). Tests include proc copy faults and exact input errors,
UID/name/PID gates, all four CPU choices, affinity refusal, animation ranges,
unprivileged write denial, real FIFO transitions/CPU7 binding and restoration,
and kernel refusal to unload the registered restricted-hook owner. There are no
physical mailbox, charger, fingerprint, reboot or PMIC operations in this test.
The first matrix failed before loading the candidate because its fresh QEMU DT
lacked a model property; the corrected test sets its genuine dummy-virt model.

The migrated system libdw cannot process this compiler's DWARF reliably. The
successful build uses UNCHANGED kernel gendwarfksyms objects relinked to the
already pinned Android kernel-build-tools libdw/libelf with LLVM's host linker.
It retains the original DWARF5/Zstd, CFI, sanitizers and symbol-version checks;
no kernel config or generator logic is changed. See the lab host-tool manifest.

Remaining before deployment
----------------------------

Init/proc-allocation failures, concurrent role replacement and exit, the
SurfaceFlinger branch, scheduler/affinity operation faults, cpuset/hotplug races,
Android service/SELinux permission compatibility, and physical policy behavior
need more coverage. The exact CPU-selection export has no in-tree consumer and
must not be advertised as active kernel placement. Keep the unresolved stage
guard until these integration decisions are reviewed. A flash ZIP with fake or
unverified entries is not a substitute for those gates.
