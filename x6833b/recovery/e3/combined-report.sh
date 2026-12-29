#!/system/bin/sh
# Run from the init namespace after the real OrangeFox process has started.
[ "$(tr -d '\000' </proc/device-tree/model)" = linux,dummy-virt ] || exit 1
[ -c /dev/fox_testfb ] && [ ! -b /dev/block/sdc ] || exit 1
failures=0
failed() {
    echo "BOOT-TEST E3 combined FAIL $*"
    failures=$((failures+1))
}
[ -f /tmp/e3-combined-prepared ] || failed 'missing-preflight'
[ "$(getprop init.svc.recovery)" = running ] || failed 'recovery-not-running'
[ "$(uname -r)" = "$(cat /e3-kernel.release)" ] || failed 'kernel-release'
sha256sum -c /e3-stage.sha256 >/tmp/e3-stage-rechecked || failed 'stage-hash'
for name in $(cat /e3-optional.load); do
    normalized=$(echo "${name%.ko}" | tr - _)
    if grep -q "^$normalized " /proc/modules; then failed "optional-autoloaded $name"; fi
done
# This tests real ORS and kernel mountinfo, including GUI unmount and OEM paths.
sh /e3-mount-report || failed 'mount-report'
optional=0
while read -r name; do
    if modprobe -a -d /lib/modules "$name"; then
        optional=$((optional+1))
    else
        failed "optional-load $name"
    fi
done </e3-optional.load
{
    cat /e3-automatic.load /e3-optional.load | sed 's/\.ko$//; s/-/_/g'
    echo fox_testfb
} | sort >/tmp/e3-expected-modules
awk '{print $1}' /proc/modules | sort >/tmp/e3-actual-modules
cmp -s /tmp/e3-expected-modules /tmp/e3-actual-modules || failed 'loaded-module-set'
while read -r name; do
    [ ! -e /lib/modules/"$name".ko ] || failed "held-file $name"
done </e3-forbidden.load
[ "$optional" = "$(wc -l </e3-optional.load)" ] || failed 'optional-count'
echo "BOOT-TEST E3 combined automatic=$(wc -l </e3-automatic.load) optional=$optional loaded=$(wc -l </proc/modules)"
echo "BOOT-TEST E3 combined result=$failures"
[ "$failures" = 0 ]
