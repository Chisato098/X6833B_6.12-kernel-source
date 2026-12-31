#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Prepare separate X6833B normal-boot and vendor_dlkm trees for offline tests."""

import argparse
import hashlib
import json
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile

from module_abi import SIGNATURE, check_versions, read_symvers, verify_signatures


VERIFY = runpy.run_path(str(Path(__file__).with_name('verify-candidates.py')))
REPORT = VERIFY['REPORT']
normalize = REPORT['module_name']

# Keep the UFS, HX, USB and gauge provider sequence from E2. Dependency
# expansion adds the media/display helpers and sd_tray. The Android BSP uses
# one multi-AO DEVAPC provider across CMDQ, ADSP and CCCI. It also needs the
# MT6789 clocks and the CPU frequency controller before the second stage.
EARLY = '''
aee_aed bootprof clk-common clk-mt6789 clk-mt6789-bus clk-mt6789-mmsys clk-mt6789-img
clk-mt6789-vcodec clk-mt6789-cam clk-mt6789-audiosys clk-mt6789-mfgcfg
pinctrl-mtk-v2 pinctrl-mt6789 reset-ti-syscon mtk-scpsys mtk-scpsys-mt6789
mtk-pmic-wrap mt6397 mt6358-regulator phy-mtk-ufs rpmb irq-dbg sec_debug mrdump
ufs-mediatek-dbg blocktag ufs-mediatek-mod rpmb-mtk nvmem_mtk-devinfo mtk_wdt
mtk-pmic-keys mtk-kpd rtc-mt6397 reboot-mode syscon-reboot-mode clk-mt6789-i2c
clk-mt6789-impen clk-mt6789-disp_dsc clk-fmeter-mt6789 pinctrl-mtk-common-v2_debug
i2c-mt65xx mtk-dvfsrc mtk-dvfsrc-regulator mtk-dvfsrc-devfreq mtk-emi mtk_dramc
mtk-mmdvfs-debug mtk-dvfsrc-helper mtk-uart-apdma 8250_mtk mtk-cqdma phy-generic
phy-mtk-tphy musb_hdrc musb_main musb_boost pd_dbg_info tcpc_class tcpc_rt1711h
rt_pd_manager extcon-mtk-usb tcpci_late_sync mtk-mbox-mailbox mtk-mbox
mtk_rpmsg_mbox mtk_tinysys_ipi emi-mpu emi mtk-icc-core mm-monitor-platform-mt6789
mtk-smi mtk-mm-monitor-controller mmprofile mtk-smi-dbg mtk-mmdvfs mmqos-common
mmqos-mt6789 iommu_debug iommu_secure mtk_iommu_util mtk_iommu device-apc-mt6789
mtk-cmdq-drv-ext cmdq-platform-mt6789 cmdq_helper_inf pwm-mtk-disp leds-mtk
rt4831a_drv mtk_panel_ext panel-x6833b drm_display_helper drm_dma_helper mcDrvModule
mtk_disp_notify mtk_slbc mtk_sync system_heap mtk-mml tinysys-scmi mtk-afe-external
mediatek-drm leds-mtk-disp leds-mtk-pwm spi-mt65xx x6833b-nvt cqhci mtk-mmc-dbg
mtk-mmc nvmem-mt635x-efuse mt635x-auxadc pmic_lbat_service mt6358_battery
mtk_battery_manager mediatek-cpufreq-hw mtk-socinfo sec-rng
'''.split()

# Keep these in the ABI report, out of the automatic load lists. In particular
# the E2 DT uses Trustonic, has no SPMI host or SC8548 roles, and has no board
# validation for vendor fast charge or debug/bring-up operations.
HOLD = set(map(normalize, '''
tkv_recovery isee iommu_test mtk-scpsys-bringup clk-bringup mtk-spmi-pmic
rt9471 sc8548_charger mtk_pep40 mtk_pep20 mtk_pep mtk_pd_charging mtk_pep50
mtk-scp-audio shrink_slabd mtk_chg_det aw862xx_haptic usb_meta fs3xxx_haptic spmi-mtk-pmif
tran_fastcharge_voltage mtk_gpueb gpueb meta
fair vcp trans_sched look_around fpsgo pnpmgr tran_fre dev_gc defrag_gc_ko
'''.split()))


def soft_edges(mod):
    for rule in mod.softdeps:
        direction = None
        for token in rule.split():
            if token in ('pre:', 'post:'):
                direction = token
            elif direction and REPORT['MODULE_NAME'].fullmatch(token):
                yield direction, normalize(token)
            else:
                raise ValueError(f'{mod.path.name}: invalid soft dependency {rule!r}')


def ordered(mods, roots, previous=()):
    """Expand hard and pre dependencies. Post dependencies stay in modules.softdep."""
    order, seen, active = [], set(previous), set()

    def visit(key):
        if key in seen:
            return
        if key in active or key not in mods:
            raise ValueError(f'cycle or missing provider: {key}')
        active.add(key)
        for dep in mods[key].depends:
            visit(dep)
        for kind, dep in soft_edges(mods[key]):
            if kind == 'pre:':
                visit(dep)
        active.remove(key)
        order.append(key)
        seen.add(key)

    for root in roots:
        visit(root)
    return order


def validate_rc(mods, rc, automatic):
    """Check the boot/ready=yes path and report the separate ready=no race.

    Android insmod bypasses modules.dep. init.wmt_drv.rc inserts WMT on boot;
    init.bt_drv.rc also tries BT on ready=no, even in charger mode before
    BTIF, connadp and WMT exist. Only ready=yes can rely on WMT. The vendor
    WLAN action inserts its character device immediately before the driver.
    """
    ready = set(automatic)
    on_yes = {'bt_drv_connac1x', 'wmt_chrdev_wifi', 'wlan_drv_gen4m_6789',
              'gps_drv_stp', 'gps_pwr', 'fmradio_drv_mt6631_6635'}
    deferred = {}
    for key in rc:
        allowed = set(ready)
        if key in on_yes and 'wmt_drv' in rc:
            allowed.add('wmt_drv')
        if key == 'wlan_drv_gen4m_6789' and 'wmt_chrdev_wifi' in rc:
            allowed.add('wmt_chrdev_wifi')
        missing = set(mods[key].depends) - allowed
        if missing or key in ready:
            raise ValueError(f'unsafe insmod order: {key}, unavailable {sorted(missing)}')
        if key == 'bt_drv_connac1x' and set(mods[key].depends) - ready:
            deferred[key] = sorted(set(mods[key].depends) - ready)
    return deferred


def plan(mods, report):
    def roots(label):
        return [normalize(n) for n in report['stock'][label].values() if n.endswith('.ko')]

    early = ordered(mods, map(normalize, EARLY))
    required = set(map(normalize, REPORT['STORAGE_ROOTS']))
    if required - set(early):
        raise ValueError('storage provider deferred past first-stage mount')
    main = roots('vendor_boot.load') + roots('vendor_dlkm.load')
    late = ordered(mods, (k for k in main if k not in HOLD), early)
    rc = [k for k in roots('vendor_dlkm.insmod')
          if k not in HOLD and k not in roots('vendor_dlkm.load')]
    optional = ordered(mods, (k for k in roots('vendor_dlkm.optional') if k not in HOLD),
                       early + late + rc)
    validate_rc(mods, rc, early + late)
    if HOLD.intersection(early + late + rc + optional):
        raise ValueError('a held driver was added via a dependency')
    for stock, result in report['stock']['vendor_dlkm.insmod'].items():
        if result.endswith('.ko') and result != stock:
            raise ValueError(f'insmod requires the exact path {stock}')
    return early, late, rc, optional


def metadata(mods, keys, auto, prefix, previous=()):
    """Android reads text metadata. Early providers leave the filesystem at SwitchRoot."""
    paths = {key: f'{prefix}/{mods[key].path.name}' for key in keys}
    earlier = set(previous)
    if len(paths) != len(keys) or earlier.intersection(keys) or not set(auto) <= paths.keys():
        raise ValueError('duplicate or unassigned module')
    dep, aliases, soft, external, skipped = [], [], [], {}, []
    for key in keys:
        m = mods[key]
        deps = []
        for provider in m.depends:
            if provider in earlier:
                external.setdefault(m.path.name, []).append(mods[provider].path.name)
            elif provider in paths:
                deps.append(paths[provider])
            else:
                raise ValueError(f'{key}: unassigned provider {provider}')
        # libmodprobe recursively walks the hard dependencies in reverse.
        dep.append(paths[key] + ':' + ''.join(' ' + path for path in reversed(deps)))
        for alias in m.aliases:
            if not alias or any(c.isspace() for c in alias):
                # ASoC's descriptive alias cannot be expressed in Android's
                # three-token syntax. Its platform module is loaded by name.
                skipped.append([m.path.name, alias])
            else:
                aliases.append(f'alias {alias} {key}')
        for kind, target in soft_edges(m):
            if target in earlier:
                continue
            if target not in paths:
                raise ValueError(f'{key}: unassigned soft dependency {target}')
            soft.append(f'softdep {key} {kind} {target}')
    files = {'modules.dep': dep, 'modules.alias': aliases, 'modules.softdep': soft,
             'modules.load': [mods[k].path.name for k in auto]}
    return files, external, skipped


def emit(root, mods, keys, auto, prefix, strip, previous=()):
    directory = root / prefix.lstrip('/')
    directory.mkdir(parents=True)
    files, external, skipped = metadata(mods, keys, auto, prefix, previous)
    for key in keys:
        m = mods[key]
        dest = directory / m.path.name
        if m.path.read_bytes().endswith(SIGNATURE):
            shutil.copyfile(m.path, dest)
        else:
            subprocess.run([strip, '--strip-debug', '-o', dest, m.path], check=True)
        dest.chmod(0o644)
    for name, lines in files.items():
        path = directory / name
        path.write_text(''.join(line + '\n' for line in lines))
        path.chmod(0o644)
    return directory, external, skipped


def stage(bundle, out, strip):
    inventory = REPORT['inventory']([bundle / 'modules'])
    report = VERIFY['validate'](bundle, inventory)
    magic = next(iter(inventory.values()))[0].vermagic
    mods = {normalize(n): REPORT['choose_module'](normalize(n), inventory, magic)
            for n in report['checks']['boot+all']['dependency_order']}
    early, late, rc, optional = plan(mods, report)
    first, _, ignored1 = emit(out / 'vendor_boot', mods, early, early, '/lib/modules', strip)
    second, external, ignored2 = emit(out, mods, late + rc + optional, late,
                                      '/vendor_dlkm/lib/modules', strip, early)
    deployed = REPORT['inventory']([first, second])
    order = early + late + rc + optional
    selected = [REPORT['choose_module'](k, deployed, magic) for k in order]
    for k, m in zip(order, selected):
        orig = mods[k]
        if (m.depends, m.softdeps, m.aliases, m.firmware) != (
                orig.depends, orig.softdeps, orig.aliases, orig.firmware):
            raise ValueError(f'metadata changed for {k}')
    count, errors = check_versions(selected, read_symvers(bundle / 'vmlinux.symvers'))
    if errors:
        raise ValueError('\n'.join(errors[:30]))
    signed = [m.path for m in selected if m.path.name in report['signed']]
    verify_signatures(signed, (bundle / 'module-cert.x509').read_bytes())
    result = {'purpose': 'Offline module-load test only; no firmware, ROM metadata or AVB chain.',
              'release': report['release'], 'symbol_versions': count,
              'early_dependencies': external, 'unrepresentable_aliases': ignored1 + ignored2,
              'declared_firmware': {m.path.name: m.firmware for m in selected if m.firmware},
              'sha256': {str(p.relative_to(out)): hashlib.sha256(p.read_bytes()).hexdigest()
                         for d in (first, second) for p in sorted(d.iterdir())}}
    for label, keys in [('vendor_boot', early), ('vendor_dlkm', late), ('insmod', rc),
                        ('optional', optional), ('held', sorted(mods.keys() - set(order)))]:
        result[label] = [mods[k].path.name for k in keys]
        print(f'{label}: {len(keys)}', flush=True)
    for name, contents in [('candidates.json', report), ('stages.json', result)]:
        (out / name).write_text(json.dumps(contents, indent=2) + '\n')
    print(f'Staged {len(selected)} modules: {count} symbol versions OK')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('bundle', type=Path)
    parser.add_argument('output', type=Path, help='new directory')
    parser.add_argument('--strip', default='llvm-strip')
    args = parser.parse_args()
    if args.output.exists():
        parser.error('output must be a new directory')
    with tempfile.TemporaryDirectory(dir=args.output.parent) as temp:
        root = Path(temp) / 'stage'
        stage(args.bundle, root, args.strip)
        root.rename(args.output)
