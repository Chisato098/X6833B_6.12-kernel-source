#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Create a diskless QEMU virt device tree and two synthetic CPU frequency domains."""
import argparse
from pathlib import Path
import re
import struct
import subprocess
import tempfile

# Space inside the reserved 2 MiB synthetic SRAM, outside all MMIO windows.
# log_store reads a native little-endian mem_desc_ls, not two FDT cells.
LOG_OFFSET = 0xb0000
LOG_DESCRIPTOR = struct.pack('<II', 0x70000000 + LOG_OFFSET, 0x100)

NODES = '''
    reserved-memory {
        #size-cells = <2>;
        #address-cells = <2>;
        ranges;
        sram@70000000 {
            reg = <0 0x70000000 0 0x200000>;
            no-map;
        };
        mblock-14-tkv-reserved {
            compatible = "mediatek,tkv-reserved";
            reg = <0 0xffff7000 0 0x8000>;
            no-map;
        };
    };
    cpuhvfs@70000000 {
        compatible = "mediatek,cpuhvfs";
        reg = <0 0x70000000 0 0x10000>, <0 0x70010000 0 0x10000>;
    };
    dvfs: cpufreq@70020000 {
        compatible = "mediatek,cpufreq-hw";
        #performance-domain-cells = <1>;
        reg = <0 0x70020000 0 0x1000>, <0 0x70021000 0 0x1000>;
    };
    eas-info {
        compatible = "mediatek,eas-info";
        version = <550>;
        legacy-api-support = <1>;
        csram-base = <0x70010000>;
        offs-cap = <0xfa0>;
        offs-thermal-limit = <0x1208 0x120c 0x1210>;
        freq-based-cost = <1>;
    };
    spm@70030000 {
        compatible = "mediatek,sleep";
        status = "disabled";
        reg = <0 0x70030000 0 0x10000>;
        interrupts = <0 137 4>;
    };
    mcusys@70040000 {
        compatible = "mediatek,mcusys-ctrl";
        reg = <0 0x70040000 0 0x10000>;
    };
    cpupm@70050000 {
        compatible = "mediatek,cpupm-sysram";
        reg = <0 0x70050000 0 0x10000>;
    };
    dcm@70060000 {
        compatible = "mediatek,mt6789-dcm";
        reg = <0 0x70060000 0 0x1000>, <0 0x70070000 0 0x1000>,
              <0 0x70080000 0 0x5000>, <0 0x70090000 0 0x5000>,
              <0 0x700a0000 0 0x1000>;
        reg-names = "infracfg_ao", "infra_ao_bcrm", "mcusys_par_wrap", "mp_cpusys_top", "cpccfg_reg";
    };
    camisp-legacy {
        compatible = "mediatek,camisp_legacy";
        mediatek,platform = "mt6789";
        status = "disabled";
    };
    dpmaif {
        mediatek,dpmaif-cap = <66>;
        status = "disabled";
        compatible = "mediatek,dpmaif";
    };
    mddriver {
        mediatek,mdhif-type = <6>;
        status = "disabled";
        compatible = "mediatek,mddriver";
    };
    cmdq-config {
        cmdq-first-err-disable = <0>;
        sec-cmdq-enable = <1>;
        gce-core-num = <1>;
    };
'''


def registers(malformed=False):
    data = bytearray(0x200000)
    # Pre-LK2 signature observed on the device: the 6.12 reader must reject
    # this layout without dereferencing a DRAM pointer or writing a log.
    struct.pack_into('<I', data, LOG_OFFSET, 0xabcd1234)
    pos = 0x10fa0
    for index, (top, fmax) in enumerate(((512, 2000), (1024, 2200))):
        base = 0x20000 + index * 4096
        for i in range(17):
            step = min(i, 15)
            struct.pack_into('<I', data, base + i * 4, fmax - 80 * step)
            struct.pack_into('<I', data, base + 0x90 + i * 4, (index + 1) * (600000 - step * 32000))
            cap = top * (fmax - 80 * step) // fmax
            if malformed and index == 1 and i == 7:
                cap = 0
            struct.pack_into('<H', data, pos, cap)
            pos += 2
        struct.pack_into('<I', data, base + 0x8c, 3)
        struct.pack_into('<I', data, base + 0x114, 25)
    return data


def tree(path):
    with tempfile.TemporaryDirectory(dir=path.parent) as tmp:
        base = Path(tmp) / 'base.dtb'
        subprocess.run(['qemu-system-aarch64', '-machine', f'virt,gic-version=3,virtualization=on,dumpdtb={base}',
                        '-cpu', 'max', '-smp', '8', '-m', '3072', '-nodefaults', '-nic', 'none',
                        '-nographic', '-monitor', 'none', '-serial', 'stdio'], check=True,
                       stdin=subprocess.DEVNULL, timeout=15)
        dts = subprocess.check_output(['dtc', '-q', '-I', 'dtb', '-O', 'dts', base], text=True)
        if 'compatible = "linux,dummy-virt";' not in dts:
            raise ValueError('QEMU virt base required')
        dts = dts.replace('compatible = "linux,dummy-virt";',
                          'compatible = "linux,dummy-virt", "mediatek,MT6789";\n'
                          'model-external-name = "Infinix X6833B";', 1)
        if not re.search(r'^\s*model\s*=', dts, re.M):
            dts = dts.replace('/ {', '/ {\n\tmodel = "linux,dummy-virt";', 1)
        dts = re.sub(r'^\s*(?:rng|kaslr)-seed\s*=.*?;', '', dts, flags=re.M)
        if dts.count('chosen {') != 1:
            raise ValueError('expected a single /chosen node')
        dts = dts.replace('chosen {', 'chosen {\n\t\tlog_store = [' + LOG_DESCRIPTOR.hex(' ') + '];')
        a, b = dts.index('cpu-map {'), dts.index('cpu@0 {')
        groups = []
        for group, ids in enumerate((range(6), range(6, 8))):
            cores = ' '.join(f'core{i} {{ cpu = <&labcpu{cpu}>; }};' for i, cpu in enumerate(ids))
            groups.append(f'cluster{group} {{ {cores} }};')
        dts = dts[:a] + 'cpu-map { ' + ' '.join(groups) + ' };\n' + dts[b:]
        for cpu in range(8):
            pattern = f'cpu@{cpu} {{'
            if dts.count(pattern) != 1:
                raise ValueError('unexpected CPU topology')
            dts = dts.replace(pattern, f'labcpu{cpu}: {pattern}\n'
                              f'performance-domains = <&dvfs {int(cpu >= 6)}>;\n'
                              f'capacity-dmips-mhz = <{550 if cpu < 6 else 1000}>;')
        dts = dts[:dts.rindex('};')] + NODES + '\n};\n'
        dtb = subprocess.check_output(['dtc', '-q', '-I', 'dts', '-O', 'dtb', '-'], input=dts.encode())
        with path.open('xb') as output:
            output.write(dtb)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    args = parser.parse_args()
    args.directory.mkdir()
    tree(args.directory / 'lab.dtb')
    (args.directory / 'sram.bin').write_bytes(registers())
    (args.directory / 'bad-sram.bin').write_bytes(registers(True))
