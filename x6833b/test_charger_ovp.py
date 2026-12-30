# SPDX-License-Identifier: GPL-2.0-only
"""Actual checked OVP bit-operation tests; not a controller guardian/phone test."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class ChargerOVPTest(unittest.TestCase):
    def test_checked_mt6357_field_and_faults_under_sanitizers(self):
        header = Path(__file__).resolve().parents[1] / 'kernel_device_modules-6.12/drivers/power/supply'
        code = r'''
#include <assert.h>
#include <stdio.h>
#include "mtk_charger_ovp.h"
struct ram { unsigned int value,writes,reads;int write_error,read_error;bool ignore; };
static int update(void *data,unsigned int addr,unsigned int mask,unsigned int value) {
    struct ram *r=data;r->writes++;
    assert(addr==0xb88 && mask==0x800 && !(value&~mask));
    if(r->write_error) return r->write_error;
    if(!r->ignore) r->value=(r->value&~mask)|value;
    return 0;
}
static int read_value(void *data,unsigned int addr,unsigned int *value) {
    struct ram *r=data;r->reads++;assert(addr==0xb88);
    if(r->read_error) return r->read_error;
    *value=r->value;return 0;
}
int main(void) {
    unsigned int checks=0;
    for(unsigned int initial=0;initial<65536;initial++) for(int enable=0;enable<2;enable++) {
        struct ram r={.value=initial};struct mtk_ovp_io io={&r,update,read_value};
        assert(!mtk_ovp_mt6357_program(&io,enable));checks++;
        assert(r.value==((initial&~0x800u)|(enable?0x800u:0)) && r.writes==1 && r.reads==1);checks++;
    }
    int errors[]={1,7,-EIO,-EREMOTEIO,-ETIMEDOUT,-ENODEV,-EOPNOTSUPP};
    for(unsigned int i=0;i<sizeof(errors)/sizeof(*errors);i++) {
        struct ram r={.value=0,.write_error=errors[i]};struct mtk_ovp_io io={&r,update,read_value};
        int expected=errors[i]>0?-EIO:errors[i];
        assert(mtk_ovp_mt6357_program(&io,true)==expected && r.writes==1 && !r.reads);checks++;
        r=(struct ram){.read_error=errors[i]};
        assert(mtk_ovp_mt6357_program(&io,true)==expected && r.writes==1 && r.reads==1);checks++;
    }
    struct ram r={.ignore=true};struct mtk_ovp_io io={&r,update,read_value};
    assert(mtk_ovp_mt6357_program(&io,true)==-EIO);checks++;
    r.value=0x800;assert(mtk_ovp_mt6357_program(&io,false)==-EIO);checks++;
    assert(mtk_ovp_mt6357_program(0,true)==-EINVAL);checks++;
    io.update=0;assert(mtk_ovp_mt6357_program(&io,true)==-EINVAL);checks++;
    io.update=update;io.read=0;assert(mtk_ovp_mt6357_program(&io,true)==-EINVAL);checks++;
    printf("CHECKED-OVP checks=%u result=0\n",checks);
}
'''
        with tempfile.TemporaryDirectory(dir='/tmp/opencode') as temporary:
            root = Path(temporary)
            (root / 'test.c').write_text(code)
            subprocess.run(['clang', '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                            '-I' + str(header), str(root / 'test.c'), '-o', str(root / 'test')], check=True)
            result = subprocess.run([str(root / 'test')], text=True, capture_output=True, check=True)
            self.assertIn('CHECKED-OVP checks=262163 result=0', result.stdout)
