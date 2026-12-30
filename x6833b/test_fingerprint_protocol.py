# SPDX-License-Identifier: GPL-2.0-only
"""Tests of the actual V908 identification implementation, not TEE/auth proof."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class FingerprintProtocolTest(unittest.TestCase):
    def test_real_protocol_faults_identity_and_atomic_publication_under_sanitizers(self):
        header = Path(__file__).resolve().parents[1] / 'kernel_device_modules-6.12/drivers/input/fingerprint/tran_stock'
        code = r'''
#include <assert.h>
#include <stdio.h>
#include "tran_fp_protocol.h"
struct ram { enum tran_fp_vendor vendor; unsigned int calls, fail; int error, reset_error; u8 id[4]; };
static int reset(void *data, u32 low, u32 high) {
    struct ram *r=data;
    assert(low==(r->vendor==TRAN_FP_SILEAD?5000:r->vendor==TRAN_FP_CHIPONE?2000:10000));
    assert(high==(r->vendor==TRAN_FP_SILEAD?3000:r->vendor==TRAN_FP_CHIPONE?5000:10000));
    return r->reset_error;
}
static int transfer(void *data, const u8 *tx, u8 *rx, unsigned int bytes) {
    struct ram *r=data; r->calls++;
    if(r->calls==r->fail) { memset(rx, 0xff, bytes); return r->error; }
    memset(rx, 0, bytes);
    if(r->vendor==TRAN_FP_GOODIX) {
        assert((r->calls==1 && bytes==3 && tx[0]==0xf0) || (r->calls==2 && bytes==5 && tx[0]==0xf1));
        if(r->calls==2) memcpy(rx+1,r->id,4);
    } else if(r->vendor==TRAN_FP_CHIPONE) {
        assert((r->calls==1 && bytes==6 && tx[0]==8 && tx[1]==0x55) || (r->calls==2 && bytes==7 && !tx[0]));
        if(r->calls==2) memcpy(rx,r->id,4);
    } else { assert(bytes==7 && tx[0]==0xfc); memcpy(rx+2,r->id,4); }
    return 0;
}
int main(void) {
    struct {enum tran_fp_vendor vendor;u8 id[4];const char *name;} cases[]={
        {TRAN_FP_GOODIX,{0x12,0x31,0,0},"GW9578"}, {TRAN_FP_GOODIX,{0x12,0x61,0,0},"GW9598"},
        {TRAN_FP_GOODIX,{5,2,2,1},"GF3956"}, {TRAN_FP_GOODIX,{5,3,2,1},"GF3976"},
        {TRAN_FP_CHIPONE,{0,0x73,0x12,0},"ICNF7312BL"}, {TRAN_FP_CHIPONE,{0,0x73,0x32,0},"ICNF7332AL"},
        {TRAN_FP_SILEAD,{0,0x57,0x61,0},"GSL6157"},{TRAN_FP_SILEAD,{0,0x59,0x61,0},"GSL6159"},
        {TRAN_FP_SILEAD,{0,0x93,0x61,0},"GSL6193"},{TRAN_FP_SILEAD,{0,0x15,0x70,0},"GSL7002"}
    };
    unsigned int checks=0;
    for(unsigned int i=0;i<sizeof(cases)/sizeof(*cases);i++) {
        struct ram r={.vendor=cases[i].vendor}; memcpy(r.id,cases[i].id,4);
        struct tran_fp_transport bus={&r,reset,transfer};
        struct tran_fp_identity result, before;
        memset(&result,0xa5,sizeof(result)); before=result;
        assert(!tran_fp_identify(&bus,r.vendor,&result));checks++;
        assert(result.vendor==r.vendor && !strcmp(result.chip,cases[i].name));checks++;
        for(unsigned int fault=1;fault<=(r.vendor==TRAN_FP_SILEAD?1u:2u);fault++) {
            int errors[]={1,2,100,-ENODEV,-EIO,-ETIMEDOUT,-ENOMEM,-EACCES};
            for(unsigned int j=0;j<sizeof(errors)/sizeof(*errors);j++) {
                r.calls=0;r.fail=fault;r.error=errors[j];result=before;
                assert(tran_fp_identify(&bus,r.vendor,&result)==(errors[j]>0?-EIO:errors[j]));checks++;
                assert(!memcmp(&result,&before,sizeof(result)) && r.calls==fault);checks++;
            }
        }
        r.calls=0;r.fail=0;r.reset_error=-EREMOTEIO;result=before;
        assert(tran_fp_identify(&bus,r.vendor,&result)==-EREMOTEIO && !r.calls);checks++;
        assert(!memcmp(&result,&before,sizeof(result)));checks++;
        r.reset_error=0;
        for(unsigned int b=0;b<256;b++) {
            if(r.vendor==TRAN_FP_GOODIX && b==0x12) continue;
            memset(r.id,b,4);r.calls=0;result=before;
            assert(tran_fp_identify(&bus,r.vendor,&result)==-ENODEV);checks++;
            assert(!memcmp(&result,&before,sizeof(result)));checks++;
        }
        assert(tran_fp_identify(&bus,TRAN_FP_VENDORS,&result)==-EINVAL);checks++;
        assert(tran_fp_identify(&bus,(enum tran_fp_vendor)-1,&result)==-EINVAL);checks++;
        assert(tran_fp_identify(NULL,r.vendor,&result)==-EINVAL);checks++;
        assert(tran_fp_identify(&bus,r.vendor,NULL)==-EINVAL);checks++;
    }
    printf("FINGERPRINT-PROTOCOL checks=%u result=0\n",checks);
}
'''
        with tempfile.TemporaryDirectory(dir='/tmp/opencode') as temporary:
            root = Path(temporary)
            (root / 'test.c').write_text(code)
            subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                            '-I' + str(header), str(root / 'test.c'), '-o', str(root / 'test')], check=True)
            result = subprocess.run([str(root / 'test')], capture_output=True, text=True, check=True)
            self.assertRegex(result.stdout, r'FINGERPRINT-PROTOCOL checks=[5-9]\d{3} result=0')
