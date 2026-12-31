# SPDX-License-Identifier: GPL-2.0-only
"""Keep TEST9's recovery checks, tracking the two OEM listeners separately."""
from pair import require, sha

ORIGINAL = '1e75772fe37b75fdc0ec6b0b8917fcfb20df545c659758f7055260a9ccaab17c'

BEFORE = b'''        /^(Start listening to secure world|run: Start listening for request from STH2)( |$)/ {if (tee==1) listen++; else bad=1}
        /^Daemon running( |$)/ {if (listen==1) ready++; else bad=1}'''
AFTER = b'''        /^Start listening to secure world( |$)/ {if (tee==1 && !ready) world++; else bad=1}
        /^run: Start listening for request from STH2( |$)/ {if (tee==1 && !ready) sth++; else bad=1}
        /^Daemon running( |$)/ {if (world || sth) ready++; else bad=1}'''
OLD_END = b'END {if (bad || tee>1 || listen>1 || ready>1) exit 2; exit !(tee==1 && listen==1 && ready==1)}'
NEW_END = b'''END {if (bad || tee>1 || world>1 || sth>1 || ready>1) exit 2
             exit !(tee==1 && (world || sth) && ready==1)}'''


def update(stage):
    # Both messages can be emitted by different threads of the same daemon.
    # A second instance of either marker still fails closed. Do not touch the
    # executable/PID filter, exact TEE version, reformat checks or later gates.
    require(sha(stage) == ORIGINAL and stage.count(BEFORE) == stage.count(OLD_END) == 1,
            'expected the original TEST9 OrangeFox service checks')
    return stage.replace(BEFORE, AFTER).replace(OLD_END, NEW_END)
