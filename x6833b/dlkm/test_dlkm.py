# SPDX-License-Identifier: GPL-2.0-only
"""Host-only guardrails for local candidate staging and verification."""
from pathlib import Path
import os
import tempfile
import unittest
import struct

import assemble as A
import assemble_e31 as E
import pack
import smoke
import fixture


class StagingTest(unittest.TestCase):
    def test_orders_transitive_providers_once(self):
        deps={'early':[],'a':['early'],'b':['a'],'root':['a','b']}
        self.assertEqual(A.order(['root','b'],deps,['early']),['a','b','root'])

    def test_rejects_cycle_or_absent_provider(self):
        for deps in ({'a':['a']},{'a':['b']}):
            with self.assertRaises(ValueError):
                A.order(['a'],deps)

    def test_current_e31_is_not_e2(self):
        self.assertNotEqual(E.IMAGE_SHA,A.IMAGE_SHA)
        self.assertEqual(E.IMAGE_SHA,smoke.E31_KERNEL)
        self.assertNotIn('camera_dip_isp6s',E.SKIP)
        self.assertIn('imgsensor_isp6s',E.SKIP)
        self.assertIn('rt9471',E.STAGE['HOLD'])
        self.assertIn('shrink_slabd',E.STAGE['HOLD'])

    def test_android_metadata_retires_ramdisk_paths(self):
        mod=A.R['Module']
        mods={n:mod(Path(n+'.ko'),A.MAGIC,d,(),(),()) for n,d in
              [('early',()),('a',('early',)),('b',('a',)),('root',('a','b'))]}
        files,external,_=E.STAGE['metadata'](mods,['a','b','root'],['root'],A.BASE.rstrip('/'),['early'])
        self.assertEqual(files['modules.load'],['root.ko'])
        self.assertEqual(files['modules.dep'][-1],
                         A.BASE+'root.ko: '+A.BASE+'b.ko '+A.BASE+'a.ko')
        self.assertEqual(external,{'a.ko':['early.ko']})
        self.assertNotIn(' /lib/modules/','\n'.join(files['modules.dep']))

    def test_rc_requires_available_provider(self):
        mod=A.R['Module']
        mods={'wmt_drv':mod(Path('wmt_drv.ko'),A.MAGIC,('missing',),(),(),())}
        with self.assertRaisesRegex(ValueError,'unsafe insmod'):
            E.STAGE['validate_rc'](mods,['wmt_drv'],[])

    def test_partition_and_fec_geometry(self):
        self.assertEqual(pack.DISK_SIZE,37847040)
        self.assertEqual(pack.FS_SIZE,37167104)
        self.assertEqual(pack.FEC_OFFSET-pack.FS_SIZE,294912)
        self.assertEqual(pack.FS_SIZE%4096,0)

    def test_android_names_are_strict_and_unique(self):
        with tempfile.TemporaryDirectory() as t:
            p=Path(t)/'modules.load'
            p.write_text('one.ko\ntwo-three.ko\n')
            self.assertEqual(smoke.names(p),['one.ko','two-three.ko'])
            for value in ('one.ko\none.ko\n','../one.ko\n','/dev/block/foo\n','one\n'):
                p.write_text(value)
                with self.assertRaises(ValueError):
                    smoke.names(p)

    def test_pack_refuses_unexpected_tree_or_symlink(self):
        previous=Path.cwd()
        with tempfile.TemporaryDirectory() as t:
            try:
                os.chdir(t)
                Path('tree/etc').mkdir(parents=True)
                Path('tree/lib/modules').mkdir(parents=True)
                Path('tree/lib/modules/one.ko').write_bytes(b'module fixture')
                self.assertEqual(len(pack.paths()),1)
                Path('tree/lib/modules/bad').symlink_to('/dev/null')
                with self.assertRaises(ValueError):
                    pack.paths()
            finally:
                os.chdir(previous)

    def test_labels_separate_vendor_configuration(self):
        self.assertEqual(pack.label('/etc/build.prop'),'u:object_r:vendor_configs_file:s0')
        self.assertEqual(pack.label('/lib/modules/modules.dep'),'u:object_r:vendor_file:s0')

    def test_eas_is_only_a_bounded_synthetic_ram_fixture(self):
        source='\n'.join(f'cpu@{i:x} {{ phandle = <0x{0x8000+i:x}>; }};' for i in range(8))
        text,ram=fixture.eas(source)
        self.assertEqual(len(ram),0x20000)
        self.assertIn('cluster0',text)
        self.assertIn('cluster1',text)
        self.assertIn('status = "disabled"',text)
        self.assertEqual(struct.unpack_from('<4I',ram,0x10010),(1800,1400,1000,1000))
        self.assertEqual(struct.unpack_from('<8H',ram,0x10fa0),(700,500,300,300,1024,800,600,600))
        with self.assertRaisesRegex(ValueError,'8-CPU'):
            fixture.eas('cpu@0 { phandle = <0x8000>; };')


if __name__=='__main__':
    unittest.main()
