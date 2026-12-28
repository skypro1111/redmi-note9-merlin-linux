#!/bin/sh
# One-boot trial of another wmt_drv.ko, on the phone, as root. The installed module in
# /lib/modules/<release>/extra is never touched and connsys-up is not changed.
#
#   wmt_try.sh arm FILE     use FILE as wmt_drv for the NEXT boot only
#   wmt_try.sh disarm       forget it
#   wmt_try.sh status       what is armed, and which wmt_drv this boot is running
#   wmt_try.sh guarded CMD  run CMD detached with a WiFi watchdog (log: /root/wmt_try_guarded.log)
#   wmt_try.sh install FILE use FILE as wmt_drv at EVERY boot, until a boot with it is not confirmed
#   wmt_try.sh uninstall    back to the installed module from the next boot on
#
# "install" is the trial turned round, for work that needs the new module over many boots. The
# file in /lib/modules/<release>/extra is still never touched: FILE is copied to
# /var/lib/wmt-try/wmt_drv.keep.ko and /etc/modprobe.d/zz-wmt-keep.conf makes modprobe run
# /usr/local/sbin/wmt-keep in place of loading wmt_drv. At every boot that helper
#   1. looks for the marker keep.pending. If it is there, the last boot with the new module was
#      never confirmed (hang, oops, no WiFi, power key): it removes the conf file and loads the
#      installed module, in this boot and in all later ones;
#   2. otherwise writes the marker, starts the confirm job and insmods the new module. If insmod
#      fails it loads the installed module in the same boot and removes the conf file.
# The confirm job waits up to 4 minutes for the wlan0 interface. When it appears the marker is
# removed (boot confirmed). If it does not, the job reboots, and step 1 of that next boot puts
# the phone back on the installed module: one failed boot, never a loop. A reboot by hand
# before the boot is confirmed (wlan0 normally appears within a minute) also counts as failed.
#
# How it works: "arm" writes /etc/modprobe.d/zz-wmt-try.conf with
#     install wmt_drv /usr/local/sbin/wmt-try-once
# so that the `modprobe wmt_drv` of connsys-up runs that helper instead of loading the installed
# file. The helper's first action is to delete the conf file and sync: from then on every later
# boot is back on the installed module, whatever happens next (hang, oops, power key). Then it
# insmods the trial file; if that fails (bad signature, unknown symbol) it loads the installed
# module in the same boot. The modules loaded after it (wmt_chrdev_wifi, wlan_drv_gen4m, bt_drv)
# are the installed ones: modprobe sees a wmt_drv already loaded and takes it.
#
# Two nets under the trial boot:
#   - 4 minutes after the helper ran, a transient systemd timer checks that the wlan0 interface
#     exists; if the WiFi driver did not come up it reboots (into the installed set). The timer
#     is started before the trial module is loaded, so it also covers a load that never returns;
#   - a boot that hangs counts as one unconfirmed boot for U-Boot (boot_try); the limit is three
#     in a row and the trial is used up by the first.
# "guarded" is for the GPS/FM tests themselves: a function-on command that the firmware does not
# answer makes WMT reset the whole chip, and WiFi with it.
set -e
CONF=/etc/modprobe.d/zz-wmt-try.conf
DIR=/var/lib/wmt-try
KO=$DIR/wmt_drv.ko
HELPER=/usr/local/sbin/wmt-try-once
STATE=/run/wmt-try.state
# install/uninstall: every path below can be moved under WMT_TRY_PREFIX (tests/test_wmt_keep.sh)
P=${WMT_TRY_PREFIX:-}
KCONF=$P/etc/modprobe.d/zz-wmt-keep.conf
KKO=$P/var/lib/wmt-try/wmt_drv.keep.ko
KPENDING=$P/var/lib/wmt-try/keep.pending
KHELPER=$P/usr/local/sbin/wmt-keep
[ "$(id -u)" = 0 ] || { echo "run as root"; exit 2; }

write_keep_helper() {
	mkdir -p "$(dirname $KHELPER)"
	sed "s|@P@|$P|g" > $KHELPER <<'EOS'
#!/bin/sh
# Written by wmt_try.sh install. Run by modprobe in place of loading wmt_drv, at every boot.
P=@P@
CONF=$P/etc/modprobe.d/zz-wmt-keep.conf
KO=$P/var/lib/wmt-try/wmt_drv.keep.ko
PENDING=$P/var/lib/wmt-try/keep.pending
STATE=$P/run/wmt-try.state
log() { echo "wmt-keep: $*" > ${P:+$P}/dev/kmsg; }
old() {		# keep mode off, the installed module in this boot
	rm -f $CONF $PENDING; sync
	echo "$1" > $STATE
	exec modprobe --ignore-install wmt_drv
}
if [ "$1" = confirm ]; then
	n=0
	while [ $n -lt ${WMT_KEEP_WAIT:-240} ]; do
		if [ -e $P/sys/class/net/wlan0 ]; then
			rm -f $PENDING; sync
			log "wlan0 is there: this boot with the kept wmt_drv is confirmed"
			exit 0
		fi
		sleep ${WMT_KEEP_STEP:-5}; n=$((n + ${WMT_KEEP_STEP:-5}))
	done
	log "no wlan0 with the kept wmt_drv: rebooting; the next boot loads the installed module"
	sync; systemctl reboot; exit 0
fi
if [ -e $PENDING ]; then
	log "the last boot with $KO was not confirmed: back to the installed wmt_drv, keep mode off"
	old reverted
fi
# the marker first: if it cannot be written (read-only root) the new module is not loaded at all
touch $PENDING 2>/dev/null; sync	# not ': >': a failed redirection of a special builtin ends dash
[ -e $PENDING ] || { log "cannot write $PENDING: installed wmt_drv, keep mode off"; old reverted; }
systemd-run --quiet --no-block --unit=wmt-keep-confirm $P/usr/local/sbin/wmt-keep confirm \
	|| log "could not start the confirm job (the next boot will then go back to the installed module)"
OPTS=$(modprobe -c 2>/dev/null | sed -n 's/^options wmt_drv //p' | tr '\n' ' ')
echo loading > $STATE
if insmod $KO $OPTS; then
	echo kept > $STATE
	log "loaded $KO"
	exit 0
fi
log "insmod of $KO failed: installed wmt_drv in this boot, keep mode off"
old fallback
EOS
	chmod 755 $KHELPER
}

write_helper() {
	cat > $HELPER <<'EOS'
#!/bin/sh
# Written by wmt_try.sh. Run by modprobe in place of loading wmt_drv, once.
CONF=/etc/modprobe.d/zz-wmt-try.conf
KO=/var/lib/wmt-try/wmt_drv.ko
if [ "$1" = guard ]; then
	[ -e /sys/class/net/wlan0 ] && { echo "wmt-try: guard: wlan0 is there" > /dev/kmsg; exit 0; }
	echo "wmt-try: guard: no wlan0 with the trial wmt_drv, rebooting into the installed set" > /dev/kmsg
	sync; systemctl reboot; exit 0
fi
rm -f $CONF; sync
if [ -e $CONF ]; then
	# cannot make it a one-time thing (read-only root?): do not try at all
	echo "wmt-try: cannot remove $CONF, loading the installed wmt_drv" > /dev/kmsg
	exec modprobe --ignore-install wmt_drv
fi
echo "wmt-try: one-boot trial of $KO (the conf file is gone: next boot uses the installed module)" > /dev/kmsg
# the options modprobe would have passed (none in the image as built; kept for safety)
OPTS=$(modprobe -c 2>/dev/null | sed -n 's/^options wmt_drv //p' | tr '\n' ' ')
# the guard is set before the module is touched: an insmod that hangs or oopses never returns
systemd-run --quiet --no-block --unit=wmt-try-guard --on-active=240 /usr/local/sbin/wmt-try-once guard \
	|| echo "wmt-try: could not start the guard timer" > /dev/kmsg
echo loading > /run/wmt-try.state
if insmod $KO $OPTS; then
	echo trial > /run/wmt-try.state
	exit 0
fi
echo "wmt-try: insmod of the trial module failed, loading the installed wmt_drv" > /dev/kmsg
echo fallback > /run/wmt-try.state
exec modprobe --ignore-install wmt_drv
EOS
	chmod 755 $HELPER
}

case "${1:-}" in
arm)
	F=${2:?path of the trial wmt_drv.ko}
	REL=$(uname -r)
	[ "$(modinfo -F vermagic "$F" | cut -d' ' -f1)" = "$REL" ] || { echo "$F is not built for $REL"; exit 1; }
	[ "$(modinfo -F name "$F")" = wmt_drv ] || { echo "$F is not a wmt_drv module"; exit 1; }
	[ -f /lib/modules/$REL/extra/wmt_drv.ko ] || { echo "no installed /lib/modules/$REL/extra/wmt_drv.ko to fall back on"; exit 1; }
	[ ! -f $KCONF ] || { echo "keep mode is on ($KCONF): wmt_try.sh uninstall first"; exit 1; }
	mkdir -p $DIR /etc/modprobe.d; cp "$F" $KO
	write_helper
	echo "install wmt_drv $HELPER" > $CONF
	sync
	# what modprobe reads back from its configuration
	modprobe -c | grep '^install wmt_drv ' || { echo "modprobe does not see $CONF"; rm -f $CONF; exit 1; }
	echo "armed for the next boot only"
	;;
install)
	F=${2:?path of the wmt_drv.ko to keep}
	REL=$(uname -r)
	[ "$(modinfo -F vermagic "$F" | cut -d' ' -f1)" = "$REL" ] || { echo "$F is not built for $REL"; exit 1; }
	[ "$(modinfo -F name "$F")" = wmt_drv ] || { echo "$F is not a wmt_drv module"; exit 1; }
	[ -f $P/lib/modules/$REL/extra/wmt_drv.ko ] || { echo "no installed $P/lib/modules/$REL/extra/wmt_drv.ko to fall back on"; exit 1; }
	[ ! -f $P$CONF ] || { echo "a one-boot trial is armed: wmt_try.sh disarm first"; exit 1; }
	mkdir -p "$(dirname $KKO)" "$(dirname $KCONF)"
	cp "$F" $KKO
	write_keep_helper
	rm -f $KPENDING
	echo "install wmt_drv $KHELPER" > $KCONF
	sync
	modprobe -c | grep '^install wmt_drv ' || { echo "modprobe does not see $KCONF"; rm -f $KCONF; exit 1; }
	echo "kept: $KKO is loaded at every boot from the next one on; /lib/modules/$REL/extra/wmt_drv.ko stays as the fallback"
	;;
uninstall)
	rm -f $KCONF $KPENDING; sync; echo "keep mode off: the installed wmt_drv from the next boot on (the file stays in $(dirname $KKO))"
	;;
disarm)
	rm -f $CONF; sync; echo "disarmed (the trial file stays in $DIR)"
	;;
status)
	[ -f $CONF ] && echo "armed for the next boot: $(cat $CONF)" || echo "not armed"
	if [ -f $KCONF ]; then
		echo "keep mode ON: $(cat $KCONF)"
		[ -f $KPENDING ] && echo "   this boot is NOT yet confirmed (keep.pending is there): a reboot now goes back to the installed module" \
			|| echo "   this boot is confirmed"
	else
		echo "keep mode off"
	fi
	case "$(cat $STATE 2>/dev/null)" in
	kept) echo "this boot: the KEPT wmt_drv ($KKO) was loaded" ;;
	reverted) echo "this boot: keep mode was switched off (last boot unconfirmed, or the marker could not be written); the installed wmt_drv is running" ;;
	trial) echo "this boot: the TRIAL wmt_drv was loaded" ;;
	fallback) echo "this boot: the trial failed to load, the installed wmt_drv is running" ;;
	loading) echo "this boot: the trial wmt_drv was started loading and insmod has not returned" ;;
	*) echo "this boot: the installed wmt_drv (no trial ran)" ;;
	esac
	# the GPS and FM function ops are what the trial adds: their symbols tell the two apart
	if grep -qw wmt_func_gps_pre_ctrl /proc/kallsyms; then
		echo "running wmt_drv HAS the GPS/FM function ops (wmt_func_gps_pre_ctrl in /proc/kallsyms)"
	else
		echo "running wmt_drv has NO GPS/FM function ops"
	fi
	[ -e /sys/class/net/wlan0 ] && echo "wlan0: $(cat /sys/class/net/wlan0/operstate)" || echo "wlan0: missing"
	;;
guarded)
	shift; [ $# -gt 0 ] || { echo "guarded CMD..."; exit 2; }
	# Detached from the ssh session: if the test knocks WiFi out, the session dies but this goes
	# on, waits a minute for the link to come back by itself (a whole-chip reset recovers in
	# seconds when it works) and reboots if it did not. Only acts if the link was up before.
	cat > /run/wmt-try-guarded.sh <<EOS
#!/bin/sh
before=\$(cat /sys/class/net/wlan0/operstate 2>/dev/null)
echo "=== \$(date) : $*  (wlan0 before: \$before)"
$*
echo "=== exit \$?"
[ "\$before" = up ] || exit 0
for i in 1 2 3 4 5 6 7 8 9 10 11 12; do
	[ "\$(cat /sys/class/net/wlan0/operstate 2>/dev/null)" = up ] && { echo "wlan0 is up after the test"; exit 0; }
	sleep 5
done
echo "wlan0 did not come back within 60 s: rebooting"
dmesg | tail -150
sync; systemctl reboot
EOS
	chmod 755 /run/wmt-try-guarded.sh
	systemd-run --quiet --no-block --unit=wmt-try-guarded-$$ \
		-p StandardOutput=append:/root/wmt_try_guarded.log -p StandardError=append:/root/wmt_try_guarded.log \
		/run/wmt-try-guarded.sh
	echo "started; follow with: tail -f /root/wmt_try_guarded.log"
	;;
*)
	sed -n '2,10p' "$0"; exit 2 ;;
esac
