# SPDX-License-Identifier: GPL-2.0-only
import copy
import unittest

from ci_check import check
from ci_stage import profile


class CiContractTest(unittest.TestCase):
    def report(self):
        names=['mtk-lpm-plat-v1-legacy.ko','mtk-lpm-dbg-mt6789-legacy.ko']
        return {'development':True,'target_is_existing_phone_kernel':False,
                'missing':{'early':[],'modules.load':names,'rc':[]},'live':316,
                'findings':[],'markers_absent':[],'link_errors':[],'skipped':[],
                'direct':True,'finit_errors':[['/vendor/lib/modules/'+n,'-19'] for n in names]}

    def test_exact_expected_limitations_are_not_a_full_pass(self):
        result=check(self.report())
        self.assertTrue(result['ci_contract_passed'])
        self.assertFalse(result['all_modules_loaded'])
        self.assertFalse(result['physical_android_boot_tested'])

    def test_negative_controls_fail(self):
        cases=[{'live':315},{'markers_absent':['DLKM proc end 0']},{'findings':['BUG: fixture']},
               {'skipped':['scp.ko']},{'development':False},{'finit_errors':[]},
               {'target_is_existing_phone_kernel':True}]
        for changes in cases:
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                check(self.report()|changes)
        value=self.report()
        value['missing']['early']=['tkv.ko']
        with self.assertRaises(ValueError):
            check(value)

    def test_name_only_profiles_are_complete_and_disjoint(self):
        groups=[profile(n) for n in ['e31-early.load','e31-dlkm.load','e31-service.order']]
        self.assertEqual([len(n) for n in groups],[182,128,8])
        self.assertEqual(len(set(sum(groups,[]))),318)


if __name__=='__main__':
    unittest.main()
