#!/bin/bash
# Boots the ramdisk, copies the installed Debian system's journal off the phone and prints the
# last boot as text (logs/<name>.journal.txt).   ./fetch_journal.sh <name>
HERE="$(cd "$(dirname "$0")" && pwd)"; N=${1:?name}
"$HERE/radio_cycle.sh" "$N.ramdisk" >/dev/null 2>&1
T=$(mktemp -d)
"$HERE/pssh" 'mkdir -p /mnt/r; mount -o ro /dev/mmcblk0p46 /mnt/r >&2; cd /mnt/r/var/log && tar czf - journal 2>/dev/null; cd /; umount /mnt/r >&2' > "$T/journal.tgz"
docker run --rm --platform linux/arm64 -v "$T":/j debian:trixie-slim bash -c 'cd /tmp && tar xzf /j/journal.tgz; apt-get -qq update >/dev/null; apt-get -qq install -y systemd >/dev/null 2>&1; journalctl -D /tmp/journal --no-pager -b -0 -o short-monotonic > /j/journal.txt 2>&1'
cp "$T/journal.txt" "$HERE/logs/$N.journal.txt"; rm -rf "$T"; wc -l "$HERE/logs/$N.journal.txt"
