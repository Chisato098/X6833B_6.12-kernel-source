# SPDX-License-Identifier: GPL-2.0-only
"""Host tests of the actual policy arithmetic/accounting used by tran_chg.

These are not kernel runtime, NVMEM hardware or charging integration tests.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest


HEADERS = (Path(__file__).resolve().parents[1] /
           'kernel_device_modules-6.12/drivers/power/supply')


class ChargeAccountTest(unittest.TestCase):
    def test_actual_current_clamp_and_persistent_counter_under_sanitizers(self):
        code = r'''
#include <assert.h>
#include <stddef.h>
#include "tran_charge_account.h"
struct ram_store { unsigned int value; int reads, writes, read_error, write_result; bool deliver; };
static int read_count(void *data, unsigned int *out) {
    struct ram_store *s = data; s->reads++;
    if (s->read_error) return s->read_error;
    *out = s->value; return 0;
}
static int write_count(void *data, unsigned int target) {
    struct ram_store *s = data; s->writes++;
    if (s->deliver) s->value = target;
    return s->write_result;
}
int main(void) {
    bool mode = true;
    const char *valid[] = {"", "console=ttyS0", "tran_aging_mode=0",
                          "foo=\"tran_aging_mode=1\"", "not_tran_aging_mode=1"};
    for (size_t i = 0; i < sizeof(valid)/sizeof(*valid); i++) {
        assert(!tran_parse_aging_bootargs(valid[i], strlen(valid[i])+1, &mode));
        assert(!mode);
    }
    const char *enabled = "x=1\ttran_aging_mode=1\ny=2";
    assert(!tran_parse_aging_bootargs(enabled, strlen(enabled)+1, &mode) && mode);
    const char *bad[] = {"tran_aging_mode=", "tran_aging_mode=10", "tran_aging_mode=-1",
                         "tran_aging_mode=1 tran_aging_mode=0", "x=\"unterminated",
                         "tran_aging_mode=\"1\""};
    for (size_t i = 0; i < sizeof(bad)/sizeof(*bad); i++) {
        mode = true;
        assert(tran_parse_aging_bootargs(bad[i], strlen(bad[i])+1, &mode)==-EINVAL);
        assert(mode); /* no partial publication */
    }
    char embedded[] = "tran_aging_mode=1\0hidden";
    assert(tran_parse_aging_bootargs(embedded, sizeof(embedded), &mode)==-EINVAL);
    assert(tran_parse_aging_bootargs(enabled, strlen(enabled), &mode)==-EINVAL);
    assert(tran_parse_aging_bootargs(NULL, 1, &mode)==-EINVAL);
    char maximum_args[2049];
    memset(maximum_args, 'x', sizeof(maximum_args));
    maximum_args[2047]=0;
    assert(!tran_parse_aging_bootargs(maximum_args, 2048, &mode) && !mode);
    maximum_args[2047]='x'; maximum_args[2048]=0;
    assert(tran_parse_aging_bootargs(maximum_args, 2049, &mode)==-EINVAL);
    struct tran_pcb_curve c = {40, 100000, 50, 200000, 500000};
    unsigned int maximum = 0;
    for (int t = -60; t <= 40; t++) {
        assert(tran_pcb_limit(&c, t, 2000000, &maximum) == 2000000);
        assert(!maximum);
    }
    assert(tran_pcb_limit(&c, 45, 2000000, &maximum) == 1500000);
    assert(maximum == 500000);
    assert(tran_pcb_limit(&c, 20, 2000000, &maximum) == 1500000);
    assert(tran_pcb_limit(&c, 55, 2000000, &maximum) == 500000);
    assert(maximum == 2000000);
    assert(tran_pcb_limit(&c, 55, 100000, &maximum) == 100000);
    assert(!tran_pcb_limit(&c, 160, 0, &maximum));
    c.slope1 = c.slope2 = INT_MAX;
    maximum = 0;
    assert(tran_pcb_limit(&c, 160, 2000000, &maximum) == c.floor);
    assert(maximum == UINT_MAX);
    unsigned int requests[] = {0, 1, 499999, 500000, 500001, 2000000, INT_MAX, UINT_MAX};
    for (int t = -60; t <= 160; t++) {
        for (size_t i = 0; i < sizeof(requests)/sizeof(*requests); i++) {
            maximum = 0;
            unsigned int cap = tran_pcb_limit(&c, t, requests[i], &maximum);
            assert(cap <= requests[i]);
            if (t <= 40) assert(cap == requests[i] && maximum == 0);
        }
    }
    struct ram_store s = {.value = 9, .write_result = 4, .deliver = true};
    struct tran_plug_store ops = {&s, read_count, write_count};
    struct tran_plug_counter p = {.committed = 9, .target = 9};
    assert(!tran_plug_account(&p, true, &ops)); /* boot is not an edge */
    assert(!s.writes);
    assert(!tran_plug_account(&p, false, &ops));
    assert(!tran_plug_account(&p, true, &ops));
    assert(p.committed == 10 && p.target == 10 && !p.pending && s.writes == 1);
    for (int i = 0; i < 10; i++) assert(!tran_plug_account(&p, true, &ops));
    assert(s.writes == 1);
    /* A bus write may have landed despite reporting a failure. */
    assert(!tran_plug_account(&p, false, &ops));
    s.write_result = -EIO;
    assert(tran_plug_account(&p, true, &ops) == -EIO);
    assert(s.value == 11 && p.committed == 10 && p.pending);
    assert(!tran_plug_account(&p, true, &ops));
    assert(p.committed == 11 && !p.pending && s.writes == 2);
    /* No byte-count except exactly four is success. */
    int statuses[] = {0, 1, 2, 3, 5, 8, INT_MAX, -EACCES, -ETIMEDOUT};
    for (size_t i = 0; i < sizeof(statuses)/sizeof(*statuses); i++) {
        s = (struct ram_store){.value=9, .write_result=statuses[i], .deliver=false};
        p = (struct tran_plug_counter){.committed=9, .target=9};
        assert(!tran_plug_account(&p, false, &ops));
        assert(tran_plug_account(&p, true, &ops) == (statuses[i] < 0 ? statuses[i] : -EIO));
        assert(p.committed == 9 && p.target == 10 && p.pending);
        s.write_result=4; s.deliver=true;
        assert(!tran_plug_account(&p, true, &ops));
        assert(p.committed==10 && s.writes==2);
    }
    /* Count multiple observed edges while storage is unavailable. */
    s = (struct ram_store){.value=9, .read_error=-ENODEV, .write_result=4, .deliver=true};
    p = (struct tran_plug_counter){.committed=9, .target=9};
    assert(!tran_plug_account(&p, false, &ops));
    assert(tran_plug_account(&p, true, &ops)==-ENODEV);
    assert(tran_plug_account(&p, false, &ops)==-ENODEV);
    assert(tran_plug_account(&p, true, &ops)==-ENODEV);
    assert(p.target==11 && p.committed==9 && !s.writes);
    s.read_error=0;
    assert(!tran_plug_account(&p, true, &ops));
    assert(p.committed==11 && s.writes==1);
    /* Never overwrite a corrupt value or another owner's update. */
    for (unsigned int bad = 0; bad < 2; bad++) {
        s.value = bad ? UINT_MAX : 0;
        p = (struct tran_plug_counter){.committed=9, .target=9, .sampled=true};
        int before=s.writes;
        assert(tran_plug_account(&p, true, &ops)==-ESTALE);
        assert(s.writes==before && p.committed==9 && p.pending);
    }
    /* A successful byte count without matching readback is still failure. */
    s = (struct ram_store){.value=9, .write_result=4};
    p = (struct tran_plug_counter){.committed=9, .target=9, .sampled=true};
    assert(tran_plug_account(&p, true, &ops)==-EIO);
    assert(p.pending && p.committed==9);
    s = (struct ram_store){.value=INT_MAX-1, .write_result=4, .deliver=true};
    p = (struct tran_plug_counter){.committed=INT_MAX-1, .target=INT_MAX-1, .sampled=true};
    assert(!tran_plug_account(&p, true, &ops));
    assert(p.committed==INT_MAX);
    assert(!tran_plug_account(&p, false, &ops));
    assert(tran_plug_account(&p, true, &ops)==-EOVERFLOW);
    assert(p.committed==INT_MAX && p.target==INT_MAX && s.writes==1);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(dir='/tmp/opencode') as temporary:
            binary = Path(temporary) / 'charge-account'
            subprocess.run(['cc', '-x', 'c', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-I', str(HEADERS), '-o', str(binary), '-'],
                           input=code, text=True, check=True)
            subprocess.run([binary], check=True)
