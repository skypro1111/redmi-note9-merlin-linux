#!/bin/sh
# install.sh - installs the modem and mobile data service files. Enables nothing, starts nothing.
#   on the phone, as root, from the unpacked package:   sh install.sh
#   into an image tree (rootfs_build.sh):                sh install.sh --root /tmp/rootfs --kernel <release>
# Package layout (package.sh): install.sh, lib/ (stage_b deploy: stageb.sh, tools, modules, ko/),
# overlay/ (units, /etc/default files, modem-up/-down, mobile-data-up, modem-status).
# What it does:
#   - lib/ -> /usr/local/lib/modem/<release>/ (replaced as a whole; its runs/ is a link to
#     /var/log/modem). The modules are kept out of /lib/modules on purpose: the device tree has
#     nodes they match, so depmod'ed copies would load at boot before the boot is confirmed.
#   - overlay files to /; /etc/default/modem and /etc/default/mobile-data are not overwritten
#     when present (the new version goes next to them as *.new).
#   - /var/log/modem created. /var/lib/modem/nv-copy is only checked for presence; nothing in it is
#     created, read, listed or copied.
#   - on the live system: systemctl daemon-reload, and the commands to enable the units printed.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=/
KREL=$(uname -r)
while [ $# -gt 0 ]; do
	case $1 in
	--root) ROOT=$2; shift 2 ;;
	--kernel) KREL=$2; shift 2 ;;
	*) echo "usage: $0 [--root DIR] [--kernel RELEASE]"; exit 2 ;;
	esac
done
[ "$(id -u)" = 0 ] || { echo "install: run as root"; exit 1; }
case $KREL in ''|*/*|.*) echo "install: bad kernel release '$KREL'"; exit 1 ;; esac
[ -x "$HERE/lib/stageb.sh" ] && [ -d "$HERE/lib/ko" ] && [ -d "$HERE/overlay" ] || { echo "install: not a package directory: $HERE"; exit 1; }
# the modules must be built for this kernel (stageb.sh checks again before every start)
if command -v modinfo >/dev/null; then
	v=$(modinfo -F vermagic "$HERE/lib/ko/ccci_md_all.ko" 2>/dev/null | cut -d' ' -f1)
	[ "$v" = "$KREL" ] || { echo "install: modules are for '$v', not $KREL: rebuild them (stage_b/build.sh)"; exit 1; }
fi
R=${ROOT%/}
if [ "$R" = "" ] && systemctl is-active --quiet modem.service 2>/dev/null; then
	echo "install: modem.service is running; stop it first (systemctl stop modem.service, then reboot before the next start)"; exit 1
fi
L=$R/usr/local/lib/modem/$KREL
mkdir -p "$R/usr/local/lib/modem" "$R/var/log/modem"
chmod 750 "$R/var/log/modem"
rm -rf "$L.new"
cp -a "$HERE/lib" "$L.new"
rm -rf "$L.new/runs"
ln -s /var/log/modem "$L.new/runs"
chown -R 0:0 "$L.new"
rm -rf "$L"
mv "$L.new" "$L"
echo "install: $L ($(find "$L/" -type f | wc -l) files)"
# overlay
(cd "$HERE/overlay" && find . -type f) | while read -r f; do
	f=${f#./}
	d=$R/$f
	mkdir -p "$(dirname "$d")"
	case $f in
	etc/default/*)
		if [ -e "$d" ] && ! cmp -s "$HERE/overlay/$f" "$d"; then
			cp "$HERE/overlay/$f" "$d.new"; echo "install: /$f kept, new version as /$f.new"; continue
		fi ;;
	esac
	cp "$HERE/overlay/$f" "$d"
	chown 0:0 "$d"
	case $f in usr/local/sbin/*|usr/local/bin/*) chmod 755 "$d" ;; *) chmod 644 "$d" ;; esac
	echo "install: /$f"
done
if [ -d "$R/var/lib/modem/nv-copy/nvdata/md" ]; then
	echo "install: NV copy present (/var/lib/modem/nv-copy; not touched)"
else
	echo "install: NOTE no NV copy at /var/lib/modem/nv-copy: run $L/nvcopy.sh once before the first start (FSD_MODE=serve needs it)"
fi
if [ "$R" = "" ]; then
	systemctl daemon-reload
	echo "install: done. Nothing is enabled. To start the modem 150 s after every boot, with mobile data:"
	echo "  systemctl enable modem.timer mobile-data.service"
	echo "Now, once: systemctl start modem.service (mobile-data follows when enabled); state: modem-status"
	echo "Call audio (needs the -sph kernel for MODE=serve/on): systemctl enable --now mdspeech.service; settings /etc/default/mdspeech"
	echo "Phosh signal indicator (read-only ModemManager stand-in), after a test: systemctl reload dbus; systemctl enable --now mm-status-shim.service"
	python3 -c "import gi; gi.require_version('Gio', '2.0'); from gi.repository import Gio" 2>/dev/null \
		|| echo "install: NOTE mm-status-shim needs python3-gi (apt-get install --no-install-recommends python3-gi)"
	if [ -x /usr/sbin/ModemManager ]; then echo "install: NOTE ModemManager is installed: mm-status-shim will not run"; fi
fi
exit 0
