#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise SSPM memory discovery and the Mali JM probe in diskless QEMU virt."""
import argparse
from dataclasses import replace
import json
from pathlib import Path
import re
import subprocess
import tempfile

import board_dt
from build import HERE, digest, module_export_records
import gpu_lab
import guest
from pair import IMAGE_SHA, SYM_SHA, require
import runtime
from test9_stage import ANDROID, REPORT, check_versions, norm, read_symvers
from vcu_guest import clients

VALID = ('legacy', 'native', 'both', 'reserved', 'renumbered')
INVALID = ('absent', 'zero', 'unaligned', 'too-small', 'out-of-range', 'overflow', 'cells',
           'mapped', 'ambiguous', 'unrelated', 'size', 'mem-table', 'foreign', 'short-native')
MALI = gpu_lab.MALI + '.ko'
SSPM = gpu_lab.SSPM + '.ko'
SCMI = 'tinysys-scmi.ko'
CHECK = 'virt-gpu-mem.ko'


def board_nodes(merged, case):
    """Copy only the two flashlight declarations and SSPM window cells into virt."""
    require(case in ('zero', 'legacy', 'native') and digest(merged) in (board_dt.MERGED, board_dt.RELAY_MERGED),
            'use the verified DT with the stock overlay and one LK fixup, or leave both starts zero')
    board_dt.check_bindings(merged)
    dts = board_dt.decode(merged)
    core, = re.findall(r'^\tflashlight_core \{.*?^\t\};', dts, re.M | re.S)
    dup, = re.findall(r'^\t\t\tflashlight \{.*?^\t\t\t\};', dts, re.M | re.S)
    props, = re.findall(r'^\tsspm@10400000 \{(.*?)^\t\};', dts, re.M | re.S)
    cells = [l for l in props.splitlines() if re.match(r'\s*sspm[-_]res[-_]ram[-_](size|start) = ', l)]
    require(len(cells) == 4, 'wrong number of LK cells')
    return '\n'.join(cells), core + '''
        soc { compatible = "simple-bus";
            odm { compatible = "simple-bus";
    ''' + dup + '\n }; };\n'


def tree(base, case, path, model, merged=None):
    require(case in VALID + INVALID, 'unknown SSPM fixture')
    dts = subprocess.check_output(['dtc', '-q', '-I', 'dtb', '-O', 'dts', base], text=True)
    require('model = "linux,dummy-virt";' in dts and 'sram@70000000 {' in dts and
            dts.count('reserved-memory {') == 1, 'need the diskless virt tree')
    if case == 'foreign':
        dts = dts.replace('Infinix X6833B', 'other')
    addr = {'zero': '0', 'unaligned': '0x7106ffff', 'out-of-range': '0x71071000',
            'overflow': '0xfffff000', 'cells': '0x71070000 0', 'both': '0x71071000'}.get(case, '0x71070000')
    legacy = ''
    if case not in ('absent', 'native', 'reserved', 'short-native'):
        length = '0x100000' if case == 'too-small' else '0x110000'
        legacy = f'sspm_res_ram_start = <{addr}>; sspm_res_ram_size = <{length}>;'
    if case == 'mem-table':
        legacy += ' sspm-mem-tbl = <7 0x1000>;'
    phys = '0x71070000' if case in ('native', 'both', 'short-native') else '0'
    size = '0x100000' if case == 'short-native' else '0x110000'
    label = {'unrelated': 'mblock-17-SCP-reserved', 'renumbered': 'mblock-8-SSPM-reserved'}.get(
        case, 'mblock-17-SSPM-reserved')
    block = '0x180000' if case != 'size' else '0x190000'
    nomap = 'no-map;' if case != 'mapped' else ''
    ram = f'{label} {{ reg = <0 0x71000000 0 {block}>; {nomap} }};'
    if case == 'ambiguous':
        ram += 'mblock-18-SSPM-reserved { reg = <0 0x71400000 0 0x180000>; no-map; };'
    if case == 'reserved':
        ram = '''sspm-shared { compatible = "mediatek,reserve-memory-sspm_share";
                  reg = <0 0x71070000 0 0x110000>; no-map; };'''
    dts = dts.replace('sram@70000000 {', ram + '\nsram@70000000 {', 1)
    dts = dts.replace('/ {', '/ {\n x6833b,sspm-ram;', 1)
    extra = '''
        virt-scmi { scmi-plt = <5>; scmi-qos = <1>; };
        sspm@700d0000 {
            compatible = "mediatek,sspm";
            reg = <0 0x700d0000 0 0x30000>, <0 0x70110000 0 0x10000>, <0 0x70150000 0 0x80>;
            reg-names = "sspm_base", "cfgreg", "mbox_share";
            interrupts = <0 161 4>;
            interrupt-names = "ipc";
            sspm-res-ram-start = <@PHYS@>;
            sspm-res-ram-size = <@SIZE@>;
            sspm-share-region-base = <0x20000>;
            sspm-share-region-size = <0x10000>;
            @LEGACY@
        };
    '''.replace('@PHYS@', phys).replace('@SIZE@', size).replace('@LEGACY@', legacy)
    if merged:
        cells, flash = board_nodes(merged, case)
        first = extra.index('sspm-res-ram-start')
        last = extra.index('sspm-share-region-base')
        extra = extra[:first] + cells + '\n' + extra[last:].replace(legacy, '') + flash
    if model:
        extra += '''
        gpufreq_wrapper {
            compatible = "mediatek,gpufreq_wrapper";
            gpufreq-version = <2>;
            gpufreq-bringup = <1>;
            dual-buck = <0>;
            gpueb-support = <0>;
        };
        ged { compatible = "mediatek,ged"; };
        qos@70160000 {
            compatible = "mediatek,mt6893-qos";
            mediatek,qos_enable = <1>;
            reg = <0 0x70160000 0 0x100>;
            legacy-support-v1;
        };
        mali@70180000 {
            compatible = "mediatek,mali", "arm,mali-valhall";
            reg = <0 0x70180000 0 0x4000>;
            interrupts = <0 162 4>, <0 163 4>, <0 164 4>, <0 165 4>, <0 166 4>;
            interrupt-names = "GPU", "MMU", "JOB", "EVENT", "PWR";
            #cooling-cells = <2>;
        };
        '''
    subprocess.run(['dtc', '-q', '-I', 'dts', '-O', 'dtb', '-o', path, '-'], check=True,
                   input=(dts[:dts.rindex('};')] + extra + '};\n').encode())
    if merged and case != 'zero':
        # Simulate an in-place LK write inside this guest's no-map block.
        key = 'sspm_res_ram_start' if case == 'legacy' else 'sspm-res-ram-start'
        subprocess.run(['fdtput', '-tx', path, '/sspm@700d0000', key, '71070000'], check=True)


def checked(directory, mode, bundle):
    data = json.loads((directory / 'build.json').read_text())
    require(data.get('gpu') == mode and data['image'] == IMAGE_SHA and data['kernel_symvers'] == SYM_SHA and
            data['contract'] == gpu_lab.verify(bundle, directory, mode) and
            all(digest(directory / n) == h for n, h in data['modules'].items()), 'wrong ' + mode + ' build')
    return data


def providers(bundle, stage, peer, sspm, model, merged=None):
    paths = {SCMI: peer / SCMI, SSPM: sspm / SSPM}
    if model:
        manifest = json.loads((stage / 'stages.json').read_text())
        available = {}
        for part in ('vendor_boot', 'vendor_dlkm'):
            for name in manifest[part]:
                rel = part + '/lib/modules/' + name
                require(digest(stage / rel) == manifest['sha256'][rel], 'stale provider ' + name)
                available[name] = stage / rel
        if merged:
            gpu_lab.verify(bundle, available[SSPM].parent, 'sspm')
            gpu_lab.verify(bundle, available[MALI].parent, 'mali')
            paths[SSPM] = available[SSPM]
        available.update(paths)
        available[MALI] = model / MALI
        mods = {norm(n): REPORT['read_module'](p) for n, p in available.items()}
        needed = ANDROID['ordered'](mods, [norm(MALI)] + (['flashlight'] if merged else []))
        keys = [k for k in mods if k in needed]
        require(ANDROID['ordered'](mods, keys) == keys, 'incorrect GPU provider order')
        paths = {mods[k].path.name: mods[k].path for k in keys}
    paths[CHECK] = peer / CHECK
    versions, errors = check_versions([REPORT['read_module'](p) for p in paths.values()],
                                      read_symvers(bundle / 'vmlinux.symvers'))
    require(not errors, str(errors[:5]))
    return {'lib/modules/' + n: p for n, p in paths.items()}, versions


def attach_display(pair, bundle, stage, files, btf, target, replay):
    """Substitute the RAM CRTC only in this guest, after checking the production closure."""
    import display_image
    import drm_guest as drm
    from drm_lab import DRM, REPLAY
    manifest = json.loads((stage / 'stages.json').read_text())
    key, replacement = 'lib/modules/' + DRM, 'lib/modules/' + REPLAY
    production = stage / 'vendor_boot' / key
    panel_key = 'vendor_boot/lib/modules/panel-x6833b.ko'
    panel = stage / panel_key
    require(files.get(key) == production and not production.is_symlink() and
            list(files.values()).count(production) == 1 and replacement not in files and
            REPLAY not in btf and DRM not in btf, 'expected a single staged DRM provider')
    virtual = drm.check_builds(pair, bundle, target, replay, True, True)
    release = manifest['vendor_boot_sha256']
    require(release in (display_image.TEST15, display_image.TEST17, display_image.TEST19) and
            digest(production) == manifest['sha256']['vendor_boot/' + key] == display_image.RELEASES[release][DRM] and
            not panel.is_symlink() and digest(panel) == manifest['sha256'][panel_key] and
            drm.code(production) == drm.code(target / DRM) and
            drm.mode_bytes(panel, 'nt36672e_modes') == drm.mode_bytes(replay / REPLAY, 'hx_modes') and
            module_export_records(production) == module_export_records(replay / REPLAY),
            'need the matching TEST15/17/19 DRM, panel timings and exports')
    result = dict((replacement, replay / REPLAY) if k == key else (k, p) for k, p in files.items())
    mods = [REPORT['read_module'](p) for p in result.values()]
    require(all(mods) and len({norm(m.path.name) for m in mods}) == len(mods) and
            {m.path.name for m in mods if norm(DRM) in m.depends} ==
            {'ccci_md_all.ko', 'thermal_interface.ko', 'ged.ko'}, 'unexpected DRM consumer')
    # Only the host verifier's dependency label changes. No ELF is patched;
    # the loader resolves all six imports against the test module's exports.
    audit = [replace(m, depends=tuple(norm(REPLAY) if n == norm(DRM) else n for n in m.depends)) for m in mods]
    count, errors = check_versions(audit, read_symvers(bundle / 'vmlinux.symvers'))
    require(not errors, str(errors[:5]))
    btf[REPLAY] = virtual['split_btf'][REPLAY]
    return result, count


SHARED = '''
test ! -e /sys/module/mediatek_drm
for n in ged thermal_interface ccci_md_all; do test -e /sys/module/x6833b_hrt_test/holders/$n; done
id=$(cat /sys/class/drm/card0/dev)
mknod /dev/card0 c ${id%:*} ${id#*:}
mkdir /dev/dma_heap
for name in system system-uncached mtk_mm mtk_mm-uncached; do
    id=$(cat /sys/class/dma_heap/$name/dev)
    mknod /dev/dma_heap/$name c ${id%:*} ${id#*:}
done
mount -t debugfs none /sys/kernel/debug
buffers=/sys/kernel/debug/dma_buf/bufinfo
grep '^Total .* objects,' "$buffers" >/tmp/before
for bits in 32 64; do
    timeout 45 /display$bits @DISPLAY_MODE@ || { dmesg | tail -45; exit 1; }
    if test -f /proc/mgq/job_status; then
        test "$(cat /sys/module/virt_gpu_mem/parameters/record)" = ok
        awk -v b="$bits" '/^ctx:/ {c=$2} /^job:/ {print "DISPLAY-QOS:" b ":" c ":" $2}' /proc/mgq/job_status
    fi
    test "$(cat /sys/module/tinysys_scmi/parameters/errors)" = 0
    grep '^Total .* objects,' "$buffers" >/tmp/after
    cmp /tmp/before /tmp/after
    echo "DISPLAY-CLEAN:$bits"
done
echo "DISPLAY-COUNTS:$(cat /sys/module/x6833b_hrt_test/parameters/kms_counts)"
'''


def check_display(text, valid):
    expected = []
    contexts = re.findall(r'^KMS_PRIME:bits=\d+ .* ctx=(\d+)$', text, re.M)
    require(len(contexts) == len(set(contexts)) == 2 and
            not set(contexts).intersection(re.findall(r'^JM_PASS:.* ctx=(\d+) ', text, re.M)),
            'missing or reused shared Mali context')
    for bits, ctx in zip((32, 64), contexts):
        expected += [f'KMS_PANEL:bits={bits} modes=3 planes=15 caps=0x9047',
                     f'KMS_PRIME:bits={bits} UK=11.38 heaps=4 reexport=4 JS0=8 trigger=4 wait=4 ctx={ctx}',
                     f'KMS_TIMELINE:bits={bits} inputs=8 presents=4 queued=1 sf=0 matrices=4 cycle=1']
        if valid:
            # The four second fragments become HEAD at work IDs 2, 5, 10,
            # 13. The remaining trigger/wait soft jobs must not touch JS0.
            expected.append(f'DISPLAY-QOS:{bits}:{ctx}:13')
        expected.append(f'DISPLAY-CLEAN:{bits}')
    expected.append('DISPLAY-COUNTS:8 8 8 2 2 16 16 0')
    require([line for line in text.splitlines() if line.startswith(('KMS_', 'DISPLAY-'))] == expected and
            not re.search('DRM_FAIL|import buf handle fail|create Fence Object failed|empty crtc state|'
                          'lyeblob lost ID|NULL comp error|Cannot get color matrix blob', text),
            'incomplete dma-buf or sync file exchange')


def egl_clients(work, files, ndk, rom, runtime_root, vndk, gralloc=False):
    import vendor_runtime as vr
    script = ''
    for bits, arch, entry in ((64, 'aarch64-linux-android', vr.EGL64), (32, 'armv7a-linux-androideabi', vr.EGL32)):
        script += vr.install(work, files, entry, rom, runtime_root, vndk, second_abi=bits == 32, gralloc=gralloc)
        client = work / f'egl{bits}'
        subprocess.run([ndk / f'bin/{arch}31-clang', '-O2', '-Wall', '-Wextra', '-Werror',
                        HERE / 'gpu/egl_client.c', '-ldl', '-o', client], check=True)
        files[client.name] = client
    script += '''
mv /egl64 /egl32 /vendor/bin/
for bits in 64 32; do
    lib=lib
    if test "$bits" = 64; then lib=lib64; fi
    export LD_LIBRARY_PATH=/vendor/$lib
    sha256sum /vendor/$lib/libGLES_mali.so
    timeout 60 /vendor/bin/egl$bits
    test "$(cat /sys/module/tinysys_scmi/parameters/errors)" = 0
    grep '^Total .* objects,' "$buffers" >/tmp/after
    cmp /tmp/before /tmp/after
done
'''
    return script + (gralloc_clients(work, files, ndk) if gralloc else '')


def gralloc_clients(work, files, ndk):
    import hwc_guest
    for name, arch in [('gr64', 'aarch64-linux-android'), ('gr32', 'armv7a-linux-androideabi'),
                       ('hwc-client', 'aarch64-linux-android')]:
        extra = ['-DGR_HWC', HERE / 'drm/hwc_client.c'] if name == 'hwc-client' else []
        subprocess.run([ndk / f'bin/{arch}31-clang', '-O2', '-Wall', '-Wextra', '-Werror', *extra,
                        HERE / 'gpu/gralloc_client.c', '-ldl', '-o', work / name], check=True)
        files[name] = work / name
    # The shared guest keeps the DRM module loaded for GED and Mali.
    return '''
mv /gr64 /gr32 /vendor/bin/
for bits in 64 32; do
    lib=lib
    if test "$bits" = 64; then lib=lib64; fi
    export LD_LIBRARY_PATH=/vendor/$lib
    sha256sum /vendor/$lib/gralloc.common.so
    timeout 60 /vendor/bin/gr$bits
    grep '^Total .* objects,' "$buffers" >/tmp/after
    cmp /tmp/before /tmp/after
    echo GR_CLEAN:$bits
done
export LD_LIBRARY_PATH=/vendor/lib64
''' + hwc_guest.SESSION.replace('@ARG@', '') + '''
grep '^Total .* objects,' "$buffers" >/tmp/after
cmp /tmp/before /tmp/after
test "$(cat /sys/module/tinysys_scmi/parameters/errors)" = 0
echo "GR_COUNTS:$(cat /sys/module/x6833b_hrt_test/parameters/kms_counts)"
'''


def check_egl(text):
    expected = [line for bits in (64, 32) for line in (
        f'EGL_START:{bits}', 'EGL_INIT:1.4 vendor=ARM configs=25',
        'EGL_GL:Mali-G57 MC4 OpenGL ES 3.2 v1.r32p1-01eac0.394145956bc7cd8e697b330aba11e3d3',
        'EGL_END:shaders=2 draws=2 swaps=2')]
    require(re.findall('^EGL_.*', text, re.M) == expected and
            '281306ada226709f6f1fef70808479ec4e04939a0fefd4a9b6365f0a22bbbdf5  /vendor/lib64/libGLES_mali.so\n' in text and
            'cdb171d156b8c5cec47e060fbf7eb307c25dc5ff9fba17de325662ef5015cedc  /vendor/lib/libGLES_mali.so\n' in text and
            not re.search('CANNOT LINK EXECUTABLE|Fatal signal|EGL_FAIL', text), 'V753 EGL model failed')


def check_gralloc(text):
    expected = []
    for bits, lib, hash_ in [(64, 'lib64', '35f6471015f52a99e1a6c149137afa816f5dd7cb98de6d6875394808647a20cf'),
                             (32, 'lib', '47c0256841979a5e1ce9b0a9672bc4ca4132659a1c9d46dc7842066a847448ae')]:
        require(text.count(f'{hash_}  /vendor/{lib}/gralloc.common.so\n') == 1, 'wrong gralloc library')
        expected.extend(f'GR_BUFFER:{bits} case={i} heap=mtk_mm-uncached stride=1088 ged=1' for i in range(4))
        expected.extend([f'GR_PRIME:{bits} fb=4 removed=4', f'GR_CLEAN:{bits}'])
    expected.extend(expected[:4])  # composer repeats the ARM64 allocation cases
    expected.extend(['GR_CACHE:match=4 blend=4 mismatch=20 fb=4 removed=4',
                     'GR_AFBC:zero=2 explicit=2 hwc2460=2 header=167936',
                     'GR_FRAMES:hrt=6 afbc=6 linear=4 JS0=12 inputs=10 presents=6 waits=6',
                     'GR_COUNTS:14 14 8 4 3 26 26 0'])
    require(re.findall('^GR_.*', text, re.M) == expected and 'GR_FAIL' not in text,
            'incomplete gralloc, composer or DMA-BUF cleanup')


def execute(pair, bundle, fixture, busybox, log, sspm, peer, case, stage=None, model=None, baseline=False,
            llvm=None, merged=None, display=None, egl=None, gralloc=False, diagnostic=None):
    require(not gralloc or egl, 'gralloc needs the V753 EGL runtime')
    require(not egl or display, 'EGL needs the four display DMA heaps')
    require(digest(pair / 'Image') == IMAGE_SHA and digest(bundle / 'vmlinux.symvers') == SYM_SHA and
            bool(stage) == bool(model) and (not baseline or case == 'legacy') and
            (not (llvm or merged) or (model and not baseline)) and (not display or (llvm and merged)),
            'invalid guest arguments')
    checked(peer, 'peer', bundle)
    tail = '-base' if baseline else ''
    btf = checked(sspm, 'sspm' + tail, bundle)['split_btf']
    if model:
        btf.update(checked(model, 'model' + tail, bundle)['split_btf'])
    valid = int(case in VALID and not baseline)
    files, count = providers(bundle, stage, peer, sspm, model, merged)
    if display:
        from display_image import merged_hash
        from drm_lab import REPLAY
        from drm_guest import kms_tree
        release = json.loads((stage / 'stages.json').read_text())['vendor_boot_sha256']
        require(digest(merged) == merged_hash(release), 'display tree does not match vendor_boot')
        files, count = attach_display(pair, bundle, stage, files, btf, *display)
    script = runtime.START + 'echo 7 >/proc/sys/kernel/printk\ncd /lib/modules\n'
    # Keep BTF checks out of the asynchronous driver probe's console output.
    script += 'btf() { sha256sum "/sys/kernel/btf/$1" >>/tmp/live-btf; }\n'
    for f in files:
        name = Path(f).name
        if name == CHECK:
            continue
        options = ''
        if display and name == REPLAY:
            options = ' modeset=1 startup=1' if gralloc else ' modeset=1'
        script += 'insmod ' + name + options + '\n'
        if name in btf:
            script += 'btf ' + norm(name) + '\n'
        if name == SSPM:
            script += f'insmod {CHECK} valid={valid}\n'
            if valid:
                script += 'test "$(cat /sys/class/misc/sspm/sspm_alive)" = Alive\n'
            else:
                script += 'test ! -e /sys/class/misc/sspm\n'
            script += f'echo SSPM_VALID:{valid}\n'
    if model:
        script += '''for i in $(seq 1 300); do
    if dmesg | grep -qF 'kbase_platform_device_probe [end]'; then break; fi
    usleep 20000
done
'''
        if baseline:
            script += '''test ! -e /sys/bus/platform/devices/70180000.mali/driver
test -e /sys/class/misc/mali0/dev
echo MALI_ORPHAN
'''
        else:
            script += '''test -e /sys/bus/platform/devices/70180000.mali/driver
misc mali0
echo MALI_BOUND
'''
        if valid:
            script += '''grep -qx 'version: 1' /proc/mgq/job_status
for i in $(seq 1 100); do
    if [ "$(cat /sys/module/tinysys_scmi/parameters/gpu)" = 1 ]; then break; fi
    usleep 10000
done
test "$(cat /sys/module/virt_gpu_mem/parameters/record)" = ok
echo GPU_RECORD_OK
'''
        else:
            script += 'test ! -e /proc/mgq/job_status\n'
    if merged:
        script += '''test -e /sys/bus/platform/devices/flashlight_core/driver
test ! -e /sys/bus/platform/devices/soc:odm:flashlight
test -f /sys/class/flashlight_core/flashlight/flashlight_pt
test -f /sys/class/flashlight_core/flashlight/flashlight_torch
echo FLASH_SINGLE
'''
    script += '''echo 3 >/proc/sys/kernel/printk
cat /tmp/live-btf
cd /sys/module/tinysys_scmi/parameters
echo "SCMI:$(cat platform):$(cat qos):$(cat bind):$(cat gpu):$(cat errors)"
'''
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        dtb = Path(tmp) / 'virt.dtb'
        tree(fixture / 'lab.dtb', case, dtb, model, merged)
        if display:
            original, dtb = dtb, Path(tmp) / 'display.dtb'
            kms_tree(original, merged, dtb)
            work = Path(tmp).resolve() / 'display'
            work.mkdir()
            files.update({p.name.replace('client', 'display'): p for p in clients(llvm, work, HERE / 'drm/kms_client.c')})
        if llvm:
            files.update({p.name: p for p in clients(llvm, Path(tmp).resolve(), HERE / 'gpu/client.c')})
            script += '''dmesg | grep -q 'Using Dummy Model'
for bits in 32 64; do timeout 45 /client$bits; done
test "$(cat /sys/module/tinysys_scmi/parameters/errors)" = 0
'''
            if valid:
                script += '''test "$(cat /sys/module/virt_gpu_mem/parameters/record)" = ok
cat /proc/mgq/job_status
'''
            if display:
                script += SHARED.replace('@DISPLAY_MODE@', 'routed' if gralloc else 'shared')
            if egl:
                script += egl_clients(work, files, *egl, gralloc=gralloc)
            script += '''
echo 7 >/proc/sys/kernel/printk
echo 70180000.mali >/sys/bus/platform/drivers/mali/unbind
test ! -e /sys/bus/platform/devices/70180000.mali/driver
test ! -e /sys/class/misc/mali0
if dmesg | grep -E 'WARNING: CPU:|BUG:|Call trace:|Internal error:'; then exit 1; fi
echo MALI_UNBOUND
'''
        kernel, firmware = pair / 'Image', pair / 'tfa.bin'
        if diagnostic:
            from diagnostic_boot import guest_inputs
            from display_image import TEST17, TEST19
            require(gralloc and release in (TEST17, TEST19),
                    'use the TEST17 or TEST19 gralloc trial with the diagnostic boot')
            kernel, firmware = guest_inputs(diagnostic[0], bundle, pair, firmware, files, Path(tmp), diagnostic[1:])
        text = guest.run(kernel, dtb, busybox, script, files, log, timeout=300,
                         registers=fixture / 'sram.bin', firmware=firmware, request_enforcing=bool(diagnostic))
    expect = [f'SSPM_VALID:{valid}', f'SCMI:{valid}:{int(bool(model))}:{valid if model else 0}:'
              f'{valid if model else 0}:0']
    if merged:
        expect += ['FLASH_SINGLE']
        require(text.count('Parse dt pt=(2,1,2)') == 1 and 'duplicate filename' not in text,
                'wrong flashlight limits or duplicate registration')
    if display:
        check_display(text, valid)
        print('ARM32/64: four DMA heaps, PRIME round trips, 16 shared OVL buffers, 16 JS0 and eight release waits')
    if egl:
        check_egl(text)
        print('V753 ARM64/32 EGL 1.4: 25 configs, GLES 3.2, shader compilation, draw and swap on G57 model')
    if gralloc:
        import hwc_guest
        hwc_guest.validate_session(text, btf[REPLAY], False, False)
        check_gralloc(text)
        print('V753 gralloc and GED: 12 FB checks, six AFBC frames including two single-layer, 12 JS0 jobs')
    if model:
        expect += ['MALI_ORPHAN' if baseline else 'MALI_BOUND']
        if llvm:
            expect += ['MALI_UNBOUND']
            sessions = re.findall(r'^JM_PASS:(32|64) UK=11[.](\d+) G57r0p1 ctx=(\d+) JS0=2$', text, re.M)
            require([(b, m) for b, m, _ in sessions] == [(b, m) for b in ('32', '64') for m in ('38', '46')]
                    and len({c for _, _, c in sessions}) == 4 and 'JM_FAIL' not in text, 'JM ABI mismatch')
            if valid:
                require(re.findall(r'^ctx:\s+(\d+)$', text, re.M) == [sessions[-1][2]] and
                        re.findall(r'^job:\s+(\d+)$', text, re.M) == ['6'], 'missing JS0 QoS update')
        if valid:
            expect += ['GPU_RECORD_OK']
        status = -1 if baseline else 0
        require(f'kbase_platform_device_probe [end] err = {status}' in text and
                ('mtk_qos: qos_bound_enabled=1' in text) == bool(valid) and
                ('probe with driver mali failed' in text) == baseline and
                ('keeping JM active' in text) == (not valid and not baseline), 'unexpected Mali probe state')
    require(all(text.splitlines().count(s) == 1 for s in expect) and
            all(h + '  /sys/kernel/btf/' + norm(n) + '\n' in text for n, h in btf.items()) and
            text.count('X6833B LK shared window verified') == int(valid and case in ('legacy', 'renumbered')) and
            ('[SSPM] Reserved Memory Failed' in text) == (not valid) and
            not re.search('Unknown symbol|BTF mismatch|disagrees about version|module verification failed', text),
            'incomplete guest checks: ' + str(log))
    print(case, sum(n.endswith('.ko') for n in files), 'modules,', count, 'versions;', *expect)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in 'pair bundle fixture busybox log sspm peer'.split():
        parser.add_argument(key, type=Path)
    parser.add_argument('case', choices=VALID + INVALID)
    parser.add_argument('--stage', type=Path)
    parser.add_argument('--model', type=Path)
    parser.add_argument('--baseline', action='store_true')
    parser.add_argument('--llvm', type=Path, help='also run 32/64-bit clients and unbind the model')
    parser.add_argument('--merged', type=Path, help='use staged SSPM and TEST14 flashlight and LK cells')
    parser.add_argument('--display', type=Path, nargs=2, metavar=('TARGET', 'REPLAY'),
                        help='also import the same DMA buffers into the G57 and RAM OVL fixtures')
    parser.add_argument('--egl', type=Path, nargs=4, metavar=('NDK', 'ROM', 'RUNTIME', 'VNDK31'))
    parser.add_argument('--gralloc', action='store_true', help='exercise V753 gralloc and composer with --egl')
    parser.add_argument('--diagnostic', nargs=3, type=Path, metavar=('ORIGINAL_BOOT', 'BOOT_IMG', 'FIPTOOL'))
    execute(**vars(parser.parse_args()))
