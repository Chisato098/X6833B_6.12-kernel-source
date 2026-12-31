# SPDX-License-Identifier: GPL-2.0-only
"""Extend the optional TEST13 display report without changing earlier images."""
from pair import HERE, require, sha

REPORT = 'dec0cf5f820852c13bfa0a455edd7151ca82311b6bb37d3a5be3fbc7f528187e'
ATOMIC_REPORT = 'e321a7812f38a44e0ef36b9d2f7cd423562af0098ffe2f622859cd9c5a034925'
AFBC_REPORT = '161b410ef6e98694b28eb5b55f6e9886632f8f1fafe810f67d072d3dc46038d6'
VIDEO_DLKM = '99bad41e7eada5903e3ca5b648c29dc32fb82851e8a912e78027f1d3121aebdc'
TEST20 = '6c6988da3a54fe32f97442885d9a1fa5e745011c68da7d3a2c3a091e108b8f18'
MAPPING = '90ad4e6f76acbd9db7f1a010fc822599834cdbeec78f9c583cd649a18869c9d8'
DLKM = 'ebdbb08d5361d8a0550957ae35ff82f52b36f1c3b71f26333a6ecd959c1d616e'

COUNTERS = r'''        /sys[.]fox[.]d[.]stage=|scontext=u:r:recovery:s0|^recovery$|^OrangeFox/ {fox++}
        /init: starting service .recovery.|[(]\/system\/bin\/recovery[)]/ {fox++}
        /bootmode:(0x)?8([^0-9]|$)|in KPOC mode|init: processing action [(]charger[)]/ {charger++}
        /init: (starting service |Service |[.][.][.] started service |Sending signal )/ &&
            /hwcomposer|graphics[.]composer|surfaceflinger|zygote|bootanim/ {android++}
        /^SurfaceFlinger$|^BootAnimation$|^boot_progress_|^system_server$|X6833B HRT: legacy bytes=/ {android++}
        /init: processing action [(]sys[.]trans_recovery_reboot=1|sys[.]powerctl=.*reboot,tranRecovery/ {stuck++; android++}
        /init: processing action [(]sys[.]boot_completed=1|scontext=u:r:mtk_hal_light:s0/ {android++}
        /bt_drv_connac1x: Unknown symbol / {bt++}
        /[Ff]ailed to load module|Unknown symbol |disagrees about version of symbol/ {mod++}
        {lc=tolower($0)}
        lc~/fence/ && lc~/timeout|timed out/ {fence++}
        /kbase_platform_device_probe \[end\] err = 0( |$)/ {bound++}
        /kbase_platform_device_probe \[end\] err = -[0-9]+/ {failed++}
        /GPU BM init failed|keeping JM active/ {bm++}
        /\[SSPM\] Reserved Memory Failed/ {memfail++}
        /\[SSPM\] X6833B LK shared window verified/ {window++}
        lc~/mali|kbase|gralloc|libegl/ && lc~/timeout|timed out|page fault|fatal|failed|egl_bad/ {gpu++}
        lc~/atomic.*(commit|check)|addfb2|drmioctl/ && lc~/fail|invalid|error|timeout/ {kms++}
        /CRTC0 hold wakelock mtk_drm_crtc_(atomic_resume|first_enable) / {on++}
        /CRTC0 release wakelock mtk_drm_crtc_suspend / {off++}
        /mtk_disp_pwm_apply rate\[3dfd240\] clk_div\[0\] div\[3b9aca00\] high_width\[[0-9]+\] value\[[0-9]+\] period\[2559\]/ {
            if (match($0,/high_width\[[0-9]+\]/)) {
                w=substr($0,RSTART+11,RLENGTH-12)+0
                if (w<=2560 && index($0," value[" sprintf("%.0f",65536*w+2559) "]")) {
                    pwm++; last=w; if (!w) zero++
                }
            }
        }
        /leds_mtk led_debug_log[(]344[)]/ {oldled++}
        /leds_mtk led_debug_log[(]409[)]/ {newled++}
        /sys[.]powerctl=.*reboot,recovery.*[(]\/system\/bin\/recovery[)]/ {again++}'''

SUMMARY = '''             origin=(fox>0)+(android>0)+(charger>0)>1 ? "campuran" : (fox ? "OrangeFox" : (android ? "Android" : (charger ? "KPOC" : "?")))
             family=oldled && !newled ? "lama" : (newled && !oldled ? "baru" : "?")
             print "Asal=" origin " LED-log=" family " modul-err=" mod+0 " fence=" fence+0 " stuck=" stuck+0
             if (bt) print "BT-simbol=" bt+0
             if (bound || failed || bm || memfail || window) {
                 print "Mali ok/gagal=" bound+0 "/" failed+0 " BM=" bm+0 " SSPM LK/gagal=" window+0 "/" memfail+0
             }
             if (on || off || pwm || gpu || kms) {
                 print "CRTC on/off=" on+0 "/" off+0 " KMS-err=" kms+0 " GPU-err=" gpu+0
                 print "PWM-log=" pwm+0 " nol=" zero+0 " akhir=" (pwm ? last "/2560" : "?")
             }
             if (again) print "Reboot Recovery terdeteksi. Ambil pstore saat pertama masuk."'''


FRAME = r'''        /X6833B OVL: eof=[0-9]+ size=[0-9]+x[0-9]+ alpha=[0-9]+ aen=[01] afbc=[01] dim=[01]$/ {
            match($0,/eof=[0-9]+/); eof=substr($0,RSTART+4,RLENGTH-4)+0
            if (samples && eof>prev) advanced++
            samples++; prev=eof
            if (/ alpha=0 aen=1 /) transparent++
            if (/ afbc=1 /) compressed++
            if (/ dim=1$/) dim++
        }
        /vcu ipi [13] ack time out/ {vcu++}
        /init: starting service .bootanim./ {anim++}
        /v3avpud.*received signal 9/ {killed++}'''

FRAME_REPORT = '''             if (samples) print "OVL=" samples+0 " EOF-naik=" advanced+0 " alfa0=" transparent+0 " AFBC=" compressed+0 " dim=" dim+0
             if (vcu || anim || killed) print "anim-start=" anim+0 " VCU-timeout=" vcu+0 " vpud-kill=" killed+0'''


def update(script, atomic=False, afbc=False):
    require(not afbc or atomic, 'AFBC needs the atomic report')
    require(sha(script) == (AFBC_REPORT if afbc else ATOMIC_REPORT if atomic else REPORT),
            'wrong diagnostic provider')
    # Reuse the exact read-only mapping check from LAYAR2. Exclude its mount
    # and ROM inspection modes, and never display arbitrary partition digests.
    screen = (HERE / 'screen/layar.sh').read_bytes()
    mapping = screen[screen.index(b'mapping() ('):screen.index(b'echo "vendor_dlkm_sha256=')]
    require(sha(mapping) == MAPPING, 'unexpected logical partition check')
    status = (HERE / 'fox-report.sh').read_text().replace('@MAPPING@', mapping.decode()).replace('@DLKM@', DLKM)
    text = script.decode()
    release = 'TEST17' if afbc else 'TEST15' if atomic else 'TEST14'
    if atomic:
        text = text.replace('drm=TEST13', 'drm=' + release)
    counters = COUNTERS + ('\n' + FRAME if atomic else '')
    summary = SUMMARY + ('\n' + FRAME_REPORT if atomic else '')
    if afbc:
        status = status.replace('case "$dlkm" in', f'case "$dlkm" in\n    {VIDEO_DLKM}) match=TEST16 ;;')
        counters = counters.replace('dim=[01]$/', r'dim=[01]( pitch=[0-9]+ rows=[0-9]+\/[0-9]+ rgba=[01] ovl2l=[01])?$/')
        counters = counters.replace('if (/ dim=1$/) dim++', r'''if (/ dim=1( |$)/) dim++
            if (/ afbc=1 / && / rows=0\//) missing++
            if (/ afbc=1 / && / rows=0\/2464 /) repaired++
            if (/ afbc=1 / && / rows=24(60|64)\/24(60|64) /) explicit++''')
        counters += r'''
        /init: Service .bootanim. .*oneshot service took/ {ran++}
        /init: processing action [(]sys[.]boot_completed=1/ {booted=1}
        /vcodec_vcu_send_msg.*msg_id=A100 status=-5/ {a100++}'''
        summary += '''
             if (compressed) print "VPITCH nol/pulih/valid=" missing+0 "/" repaired+0 "/" explicit+0
             if (ran || booted || a100) print "anim-akhir=" ran+0 " boot-selesai=" booted+0 " A100=" a100+0'''
    for old, new in [('TEST13 / OrangeFox', release + ' / OrangeFox'),
                     ('# Only check an already mounted', status + '\n# Only check an already mounted'),
                     ('        /X6833B legacy AAL:', counters + '\n        /X6833B legacy AAL:'),
                     ('             print "HWC="', summary + '\n             print "HWC="')]:
        require(text.count(old) == 1, 'missing diagnostic section: ' + old)
        text = text.replace(old, new)
    return text.encode()
