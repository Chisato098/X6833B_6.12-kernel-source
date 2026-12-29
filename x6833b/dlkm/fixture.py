#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Generate a QEMU virt-only DT fixture. No board DT, partitions or firmware needed."""
from pathlib import Path
import argparse
import re
import struct
import subprocess
import tempfile

EXTRA = '''
/ {
    cmdq-config@0 {
        gce-core-num = <1>;
        sec-cmdq-enable = <1>;
        cmdq-first-err-disable = <0>;
    };
    // Do not touch the SCP PLL on virt. No physical SCP is present.
    scp-dvfs { compatible = "mediatek,scp-dvfs"; scp-dvfs-disable = <1>; };
    // CCMNI reads these two cells before any modem hardware is probed.
    // Leave MMIO devices disabled: there is no emulated MediaTek modem.
    mddriver {
        compatible = "mediatek,mddriver"; mediatek,mdhif-type = <6>;
        status = "disabled";
    };
    dpmaif {
        compatible = "mediatek,dpmaif"; mediatek,dpmaif-cap = <0x42>;
        status = "disabled";
    };
    reserved-memory {
        #address-cells = <2>; #size-cells = <2>; ranges;
        fake-regs@6f000000 { reg = <0 0x6f000000 0 0x00100000>; no-map; };
    };
    // Device clocks are not emulated. Give DCM five isolated RAM banks.
    dcm@6f000000 {
        compatible = "mediatek,mt6789-dcm";
        reg = <0 0x6f000000 0 0x1000>, <0 0x6f010000 0 0x1000>,
              <0 0x6f020000 0 0x5000>, <0 0x6f030000 0 0x5000>, <0 0x6f040000 0 0x1000>;
        reg-names = "infracfg_ao", "infra_ao_bcrm", "mcusys_par_wrap", "mp_cpusys_top", "cpccfg_reg";
    };
};
'''

E31 = '''
/ {
    compatible = "linux,dummy-virt", "mediatek,MT6789";
    model-external-name = "Infinix X6833B";
    // Back the fixed TKV address with guest RAM. The test kernel uses mem=768M
    // so it never allocates or initializes the remaining sparse QEMU RAM.
    memory@40000000 { reg = <0 0x40000000 0 0xc0000000>; };
    reserved-memory {
        mblock-14-tkv-reserved {
            compatible = "mediatek,tkv-reserved";
            reg = <0 0xffff7000 0 0x8000>;
            no-map;
        };
    };
};
'''

EAS = '''
/ {
    reserved-memory {
        fake-eas@6f100000 { reg = <0 0x6f100000 0 0x20000>; no-map; };
    };
    cpuhvfs {
        compatible = "mediatek,cpufreq-hybrid";
        reg = <0 0x6f100000 0 0xc00>, <0 0x6f110000 0 0x1400>;
        reg-names = "USRAM", "CSRAM";
    };
    performance-controller {
        compatible = "mediatek,cpufreq-hw";
        reg = <0 0x6f110010 0 0x120>, <0 0x6f110130 0 0x120>;
        #performance-domain-cells = <1>;
        phandle = <0x9100>;
    };
    eas-info {
        compatible = "mediatek,eas-info";
        csram-base = <0x6f110000>;
        offs-cap = <0xfa0>;
        offs-thermal-limit = <0x1208 0x120c 0x1210>;
        legacy-api-support = <1>;
    };
    // Metadata query only; do not instantiate ISP MMIO or camera hardware.
    camisp-test {
        compatible = "mediatek,camisp_legacy";
        mediatek,platform = "mt6789";
        status = "disabled";
    };
};
'''


def eas(text):
    """Synthetic 6+2 topology and positive, descending three-state tables."""
    phandles={int(n,16): int(re.search(r'phandle = <(0x[0-9a-f]+)>',b)[1],16)
              for n,b in re.findall(r'cpu@([0-9a-f]+)\s*{([^{}]+)};',text)}
    if set(phandles)!=set(range(8)):
        raise ValueError('EAS fixture requires the 8-CPU virt base')
    nodes=[]
    clusters=[]
    for cluster,cpus in enumerate((range(6),range(6,8))):
        cores=''.join(f'core{i} {{ cpu = <0x{phandles[c]:x}>; }};' for i,c in enumerate(cpus))
        clusters.append(f'cluster{cluster} {{ {cores} }};')
        for c in cpus:
            nodes.append(f'cpu@{c:x} {{ performance-domains = <0x9100 {cluster}>; '
                         f'capacity-dmips-mhz = <{700 if cluster==0 else 1024}>; }};')
    dts=EAS+'\n/ { cpus { /delete-node/ cpu-map; cpu-map { '+' '.join(clusters)+' }; '+' '.join(nodes)+' }; };\n'
    ram=bytearray(0x20000)
    for cluster,freqs in enumerate(((1800,1400,1000),(2200,1700,1200))):
        off=0x10000+0x10+cluster*0x120
        struct.pack_into('<4I',ram,off,*freqs,freqs[-1])
        struct.pack_into('<3I',ram,off+0x90,900000,500000,200000)
        struct.pack_into('<I',ram,off+0x8c,3)
        struct.pack_into('<I',ram,off+0x114,1)
    struct.pack_into('<8H',ram,0x10000+0xfa0,700,500,300,300,1024,800,600,600)
    return dts,ram


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('out',type=Path)
    p.add_argument('--base',type=Path)
    p.add_argument('--e31',action='store_true',help='add QEMU-only E3.1 TKV reservation')
    p.add_argument('--eas',action='store_true',help='synthetic 6+2 CPU topology/tables, with a .ram sidecar')
    args = p.parse_args()
    if args.eas and not args.e31:
        p.error('--eas requires --e31')
    with tempfile.TemporaryDirectory() as tmp:
        base = args.base or Path(tmp)/'virt.dtb'
        if not args.base:
            subprocess.run(['qemu-system-aarch64','-machine','virt,gic-version=3,dumpdtb='+str(base),
                            '-accel','tcg','-cpu','max','-smp','8' if args.eas else '2','-m','768','-display','none',
                            '-nodefaults','-nic','none','-monitor','none','-serial','none'],check=True)
        text=subprocess.check_output(['dtc','-q','-I','dtb','-O','dts',base],text=True)
        if 'linux,dummy-virt' not in text or '0x40000000 0x00 0x30000000' not in text:
            raise ValueError('expected 768 MiB virt machine')
        extra,ram=eas(text) if args.eas else ('',b'')
        dtb=subprocess.run(['dtc','-q','-I','dts','-O','dtb'],input=(text+EXTRA+(E31 if args.e31 else '')+extra).encode(),
                           stdout=subprocess.PIPE,check=True).stdout
        with args.out.open('xb') as f:
            f.write(dtb)
        if ram:
            with args.out.with_suffix('.ram').open('xb') as f:
                f.write(ram)


if __name__=='__main__':
    main()
