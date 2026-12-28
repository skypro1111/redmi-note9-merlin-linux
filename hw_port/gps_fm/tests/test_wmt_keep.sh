#!/bin/sh
# Dry run of "wmt_try.sh install" (keep mode) in the test container: every path is moved under
# a scratch prefix and modprobe, insmod, modinfo, systemd-run and systemctl are stand-ins that
# write what they were asked to do into a log. It checks the decisions of the helper over a
# sequence of boots; it does not load a module.
set -e
T=/tmp/keep; rm -rf $T; mkdir -p $T/bin $T/root
R=$T/root; LOG=$T/calls.log
fail() { echo "TEST FAIL: $*"; cat $LOG 2>/dev/null; exit 1; }
REL=$(uname -r)
mkdir -p $R/lib/modules/$REL/extra $R/etc/modprobe.d $R/run $R/dev $R/sys/class/net
echo old > $R/lib/modules/$REL/extra/wmt_drv.ko; echo new > $T/new.ko
for c in modprobe insmod modinfo systemd-run systemctl sync; do
	cat > $T/bin/$c <<EOS
#!/bin/sh
echo "$c \$*" >> $LOG
case "$c \$*" in
"modinfo -F vermagic"*) echo "$REL SMP preempt mod_unload aarch64" ;;
"modinfo -F name"*) echo wmt_drv ;;
"modprobe -c") cat $R/etc/modprobe.d/*.conf 2>/dev/null ;;
"insmod "*) [ ! -e $T/insmod_fails ] ;;
esac
EOS
	chmod 755 $T/bin/$c
done
export PATH=$T/bin:$PATH WMT_TRY_PREFIX=$R WMT_KEEP_WAIT=2 WMT_KEEP_STEP=1
S=/w/scripts/wmt_try.sh
H=$R/usr/local/sbin/wmt-keep
boot() { : > $LOG; rm -f $R/run/wmt-try.state; if [ -f $R/etc/modprobe.d/zz-wmt-keep.conf ]; then sh $H; else echo "modprobe wmt_drv (installed)" >> $LOG; fi; }

sh $S install $T/new.ko > $T/i.log || { cat $T/i.log; fail "install"; }
grep -q "^install wmt_drv $H$" $R/etc/modprobe.d/zz-wmt-keep.conf || fail "conf file"
[ "$(cat $R/lib/modules/$REL/extra/wmt_drv.ko)" = old ] || fail "the installed module was touched"
# boot 1: new module loads, WiFi comes up, confirmed
boot; grep -q "^insmod $R/var/lib/wmt-try/wmt_drv.keep.ko" $LOG && grep -q "systemd-run .*wmt-keep confirm" $LOG || fail "boot 1 did not load the kept module"
[ -e $R/var/lib/wmt-try/keep.pending ] || fail "no marker during boot 1"
mkdir -p $R/sys/class/net/wlan0; sh $H confirm
[ ! -e $R/var/lib/wmt-try/keep.pending ] && ! grep -q "systemctl reboot" $LOG || fail "boot 1 not confirmed"
echo "ok: boot with WiFi: kept module loaded, boot confirmed, marker removed"
# boot 2: loads again
boot; grep -q "^insmod " $LOG || fail "boot 2"; sh $H confirm
# boot 3: new module loads but no wlan0 -> the confirm job reboots; boot 4 is on the installed module for good
rmdir $R/sys/class/net/wlan0
boot; grep -q "^insmod " $LOG || fail "boot 3"
sh $H confirm; grep -q "^systemctl reboot" $LOG || fail "no reboot without wlan0"
[ -e $R/var/lib/wmt-try/keep.pending ] || fail "marker gone after a failed boot"
boot; grep -q "^modprobe --ignore-install wmt_drv" $LOG && ! grep -q "^insmod " $LOG || fail "boot 4 did not fall back"
[ ! -e $R/etc/modprobe.d/zz-wmt-keep.conf ] && [ "$(cat $R/run/wmt-try.state)" = reverted ] || fail "keep mode still on after the fallback"
boot; grep -q "installed" $LOG && ! grep -q "^insmod " $LOG || fail "boot 5 not on the installed module"
echo "ok: boot without WiFi: one reboot, then the installed module in every later boot (no loop)"
# a hang or power cut during a boot with the new module (no confirm job ever ran) -> next boot falls back
sh $S install $T/new.ko > /dev/null
boot; boot
grep -q "^modprobe --ignore-install wmt_drv" $LOG && [ ! -e $R/etc/modprobe.d/zz-wmt-keep.conf ] || fail "unconfirmed boot not reverted"
echo "ok: boot that never reached the confirm job: the next boot is on the installed module"
# insmod fails -> installed module in the same boot, keep mode off
sh $S install $T/new.ko > /dev/null; : > $T/insmod_fails
boot; grep -q "^modprobe --ignore-install wmt_drv" $LOG && [ ! -e $R/etc/modprobe.d/zz-wmt-keep.conf ] && [ ! -e $R/var/lib/wmt-try/keep.pending ] || fail "insmod failure"
[ "$(cat $R/run/wmt-try.state)" = fallback ] || fail "state after insmod failure"
rm -f $T/insmod_fails
echo "ok: insmod failure: installed module in the same boot, keep mode off"
# marker cannot be written -> new module is not loaded
sh $S install $T/new.ko > /dev/null; rm -rf $R/var/lib/wmt-try; : > $R/var/lib/wmt-try
boot; ! grep -q "^insmod " $LOG && grep -q "^modprobe --ignore-install wmt_drv" $LOG || fail "loaded the new module without a marker"
rm -f $R/var/lib/wmt-try
echo "ok: marker cannot be written: the new module is not loaded"
sh $S install $T/new.ko > /dev/null; sh $S uninstall > /dev/null
[ ! -e $R/etc/modprobe.d/zz-wmt-keep.conf ] || fail "uninstall"
sh -n $S && sh -n $H
echo "ALL wmt keep TESTS PASSED"
