# X6833B Linux 6.12 — kernel source

This branch publishes **`Image.gz` only**. MediaTek BSP, board drivers, DTS,
vendor_boot/vendor_dlkm staging and their port history live in
`Chisato098/X6833B_6.12-kernel-modules`, branch `x6833b-split-6.12`.
Linux's ordinary in-tree drivers stay here. No modules repo is required to build
the kernel from a prepared Kleaf workspace.

```sh
# Linux x86_64, with pinned git-repo v2.75 on PATH (see the workflow).
# Explicit tool download: roughly 27 GB. Do not build this in Termux.
bash scripts/x6833b/fetch-workspace.sh --ws /srv/x6833b/kleaf --jobs 4
bash build.sh --ws /srv/x6833b/kleaf --out /srv/x6833b/kernel-dist --jobs 8
# Public output: /srv/x6833b/kernel-dist/Image.gz
```

For a **kernel + vendor-module pair**, follow the shared MediaTek workspace
recipe in the modules repo's README. Both scripts then share the same base
action, ABI and signing outputs. The module packager requires an exact Image.gz
hash match: independently built images are not presumed interchangeable.
Generated headers, symbol versions, BTF and signed GKI modules stay internal to
the workspace. Image.gz alone is not a module SDK.

`build.sh` refuses to overwrite a distribution directory; choose a new `--out`.
It does not build vendor targets, package boot images or flash. The opt-in
SELinux diagnostic source changes remain but are not enabled in the normal BSP
configuration. Historical build recipes are archived in the modules repo as
`.sh.txt`, not used by the build. The upstream README is preserved at
`Documentation/x6833b-upstream-readme.txt`; its old all-in-one build is obsolete.

History was split from `35521bc01e906a01488e664a511a687a253adc30` by author
**Chisato098**. The 22 pre-port commits are unchanged; device portions of later
commits are in the modules repo. The original `x6833b-oss-6.12` branch is intact.
See `migration/commit-map.tsv` in modules for rewritten commit IDs.

**Full Kleaf builds and hardware tests remain pending on Linux.** Reorganizing
these repositories does not fix the outstanding camera, gauge or charging bugs.

GPL-2.0-only; see `COPYING` and `LICENSES/` for file-specific licensing.
