#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check extracted early modules and OrangeFox tools in a diskless virt guest."""
import argparse
import json
from pathlib import Path
import tempfile

from drm_image import DRM, MODULE, SUMS, digest, validate_image, verify_build
import guest
import load
from package import GROUPS
from pair import IMAGE_SHA, NOTE, REPACK, SYM_SHA, VENDOR_SHA, require, sha
import phone_guest
from test9_stage import REPORT, check_versions, read_symvers, verify_signatures


CHECK = '''
cp /system/etc/ld.config.txt /linkerconfig/ld.config.txt
export LD_LIBRARY_PATH=/system/lib64
/system/bin/sha256sum /dev/block/by-name/vendor_boot_a
/system/bin/sh -ec '/system/bin/sha256sum -c /e3-stage.sha256 >/dev/null'
echo EARLY-SHA-OK
cd /lib/modules
cmp modules.load modules.load.recovery
/system/bin/modprobe -D -d . mediatek-drm.ko >/tmp/dep1
ln -sf toolbox_ramdisk /system/bin/modprobe
/system/bin/modprobe -D -d . mediatek-drm.ko >/tmp/dep2
cmp /tmp/dep1 /tmp/dep2
cat /tmp/dep1
echo EARLY-INDEX-OK
for m in $(cat modules.load); do load_module /lib/modules/$m; done
sha256sum /sys/kernel/btf/mediatek_drm /sys/module/mediatek_drm/notes/.note.gnu.build-id
'''


DEBUG_GUARDS = '''
cat >/system/bin/getprop <<'EOF'
#!/bin/sh
case "$1" in
    ro.bootmode) echo recovery ;;
    ro.boot.slot_suffix) echo _a ;;
    init.svc.recovery) echo running ;;
    *) exit 1 ;;
esac
EOF
test "$(uname -r)" = 6.12.121-android16-fontain-prjkt || exit 1
test "$(cat /e3-kernel.release)" = 6.12.121-android16-7-4k-x6833b-bsp || exit 1
cat >/system/bin/setprop <<'EOF'
#!/bin/sh
echo "$*" >>/tmp/fox.props
EOF
chmod 755 /system/bin/setprop
/system/bin/sh /fox-stage
test "$(cat /tmp/fox.props)" = 'sys.fox.d.reason kernel' || exit 1
echo DEBUG-GUARD:fox-stage
for mapper in fox-system fox-vendor; do
    if /system/bin/sh /$mapper --protect >/tmp/result; then exit 1; fi
    grep -Fxq 'stop=unexpected-recovery-or-slot' /tmp/result || exit 1
    grep -Fxq 'complete=0' /tmp/result || exit 1
    echo "DEBUG-GUARD:$mapper"
done
'''


def execute(boot, test9, build, pair, stage, bundle, fixture, busybox, log, test11=None,
            display=None, orangefox=None, diagnostic=None, cek20=None):
    require(not orangefox or display, 'use --display with --orangefox')
    require(not cek20 or orangefox, 'use --orangefox with TEST20')
    meta = json.loads((build / 'build.json').read_text())
    report = json.loads((build / 'image.json').read_text())
    image = build / 'vendor_boot.img'
    data = image.read_bytes()
    require(meta.get('drm') == 'target' and digest(pair / 'Image') == meta['image'] == IMAGE_SHA and
            digest(bundle / 'vmlinux.symvers') == meta['kernel_symvers'] == SYM_SHA and
            meta['contract'] == verify_build(bundle, build, 'target') and
            meta['modules'] == {DRM: digest(build / DRM)} and sha(data) == report['image_sha256'],
            'wrong DRM board inputs')
    if not display:
        validate_image(test9.read_bytes(), data, (build / DRM).read_bytes())
    if test11 or display:
        import backlight
        import backlight_guest as pwm
    if test11:
        base, (image, overlay) = data, test11
        data = image.read_bytes()
    if display:
        import display_image
        import led_lab
        base, overlay = display
        led_lab.verify(bundle, build, 'target')
    records = REPACK['unpack'](data)[0]
    paths = ['lib/modules/' + n for n in records['lib/modules/modules.load'][1].decode().splitlines()]
    manifest = json.loads((stage / 'stages.json').read_text())
    require(manifest['vendor_boot_sha256'] == VENDOR_SHA and paths == [
        'lib/modules/' + n for n in manifest['vendor_boot']], 'unexpected first stage')
    dep, = [row for row in records['lib/modules/modules.dep'][1].decode().splitlines()
            if row.startswith('/' + MODULE + ':')]
    hard = dep.split()[1:][::-1] + ['/' + MODULE]
    with tempfile.TemporaryDirectory(dir=log.parent) as tmp:
        work = Path(tmp)
        # TEST9 tools, with the actual candidate image on the read-only loop.
        dtb, extra = fixture / 'lab.dtb', ''
        if test11 or display:
            if display:
                modules = {n: (build / n).read_bytes() for n in display_image.PROVIDERS}
                require(display_image.validate(base.read_bytes(), data, modules, overlay, work, bool(orangefox)) == report,
                        'modified display manifest')
            else:
                backlight.validate(base, data, overlay, work)
            dtb = work / 'virt-pwm.dtb'
            pwm.pwm_tree(fixture / 'lab.dtb', work / 'mtk_leds-merged.dtb', dtb, 'mtk_leds')
            extra = pwm.PWM + pwm.REPORT
            if display:
                extra += 'sha256sum /sys/kernel/btf/leds_mtk /sys/module/leds_mtk/notes/.note.gnu.build-id\n'
        files, setup = phone_guest.recovery_files(boot, test9, stage, work, early=False)
        files['vendor_boot_a.img'] = image
        if test11 or display:
            files.update(pwm.reports(work, records))
        if orangefox:
            import fox_guest
            afbc = sha(modules[DRM]) == display_image.AFBC[DRM]
            atomic = afbc or sha(modules[DRM]) == display_image.ATOMIC[DRM]
            require(not cek20 or sha(data) in (display_image.TEST19, display_image.TEST21),
                    'CEK20 requires TEST19 or TEST21')
            inputs, script = fox_guest.report_checks(work, test9, records, orangefox, atomic, afbc, cek20)
            files.update(inputs)
            extra += script
        for name, (_, raw) in records.items():
            if name == SUMS or name.startswith('lib/modules/'):
                source = work / Path(name).name
                source.write_bytes(raw)
                files[name] = source
        selected = [files[p] for p in paths]
        for group in GROUPS[1:]:
            for name in manifest[group]:
                key = 'vendor_dlkm/lib/modules/' + name
                require(digest(stage / key) == manifest['sha256'][key], 'modified TEST2 file ' + name)
                selected.append(stage / key)
        count, errors = check_versions([REPORT['read_module'](p) for p in selected],
                                       read_symvers(bundle / 'vmlinux.symvers'))
        require(not errors and count == (19536 if display else 19534) and len(selected) == 344,
                f'review {count} symbol versions: ' + str(errors[:5]))
        verify_signatures([files['lib/modules/zram.ko']], (bundle / 'module-cert.x509').read_bytes())
        # The OrangeFox variant starts eight extra mksh processes, including
        # one full read of the 73,920-sector logical partition under TCG.
        kernel, firmware = pair / 'Image', pair / 'tfa.bin'
        if diagnostic:
            from diagnostic_boot import guest_inputs
            require(orangefox and sha(data) in display_image.AFBC_RELEASES,
                    'use a verified AFBC release with the diagnostic boot')
            kernel, firmware = guest_inputs(boot, bundle, pair, firmware, files, work, diagnostic)
            for name in ('fox-stage', 'fox-system', 'fox-vendor', 'e3-kernel.release'):
                files[name] = work / name
                files[name].write_bytes(records[name][1])
            extra += DEBUG_GUARDS
        text = guest.run(kernel, dtb, busybox, setup + load.HEADER + CHECK + extra + load.FOOTER,
                         files, log, timeout=1200 if orangefox else 480,
                         registers=fixture / 'sram.bin', firmware=firmware, request_enforcing=bool(diagnostic))
    if diagnostic:
        require(all(text.count(f'DEBUG-GUARD:fox-{part}\n') == 1 for part in ('stage', 'system', 'vendor')),
                'unexpected OrangeFox guard result')
        print('Diagnostic kernel: TEST17 stage and both mapping helpers stopped at the release check')
    early = load.analyze(text, {'vendor_boot': manifest['vendor_boot']})['vendor_boot']
    note = NOTE + bytes.fromhex(meta['drm_build_id'])
    require(early['loaded'] == 186 and 'EARLY-SHA-OK' in text and 'EARLY-INDEX-OK' in text and
            'Hard dependencies:\n' + '\n'.join(hard) + '\n' in text and
            sha(data) + '  /dev/block/by-name/vendor_boot_a' in text and
            meta['split_btf'][DRM] + '  /sys/kernel/btf/mediatek_drm' in text and
            sha(note) + '  /sys/module/mediatek_drm/notes/.note.gnu.build-id' in text,
            'unconfirmed load, manifest, dependency resolution or module identity')
    if display:
        led = report['modules'][led_lab.LED]
        require(led['btf'] + '  /sys/kernel/btf/leds_mtk' in text and
                led['note_sha256'] + '  /sys/module/leds_mtk/notes/.note.gnu.build-id' in text,
                'wrong live LED driver')
    if test11 or display:
        pwm.check_pwm(text, 'mtk_leds', bool(display))
        pwm.check_report(text, bool(display), bool(orangefox) and atomic, bool(orangefox) and afbc)
        if orangefox:
            fox_guest.validate_reports(text, atomic, afbc)
            if cek20:
                require(text.count('CEK20-OK\n') == 1, 'missing standalone report result')
                print('CEK20: DTBO, active PQ table, VCU events and late image checked')
            print('OrangeFox: listeners, previous boot classification, DLKM mapping and six refusals')
        print('Verified stock LED path, eight PWM states and optional OrangeFox report')
    print(f'{count:,} symbol versions, both resolvers, 215 checksums, 186/186 early, live DRM ID and BTF')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('boot', 'test9', 'build', 'pair', 'stage', 'bundle', 'fixture', 'busybox', 'log'):
        parser.add_argument(arg, type=Path)
    group = parser.add_mutually_exclusive_group()
    group.add_argument('--test11', type=Path, nargs=2, metavar=('IMAGE', 'OVERLAY'),
                       help='verify TEST11 against the TEST10 build and raw stock overlay')
    group.add_argument('--display', type=Path, nargs=2, metavar=('TEST11', 'OVERLAY'),
                       help='verify the rebuilt DRM and LED modules against TEST11 and the stock overlay')
    parser.add_argument('--orangefox', type=Path, metavar='DLKM', help='also verify the TEST14 changes')
    parser.add_argument('--cek20', type=Path, metavar='DTBO', help='exercise the standalone TEST20 report')
    parser.add_argument('--diagnostic', nargs=2, type=Path, metavar=('BOOT_IMG', 'FIPTOOL'))
    execute(**vars(parser.parse_args()))
