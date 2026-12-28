#!/bin/bash
# Join a WPA2 network from the phone's mainline ramdisk (WiFi must already be on: radio-up).
#   ./wifi_join.sh "SSID" "password"
HERE="$(cd "$(dirname "$0")" && pwd)"
[ $# -eq 2 ] || { echo "usage: $0 SSID PASSWORD"; exit 1; }
printf '%s\n%s\n' "$1" "$2" | "$HERE/pssh" '
IFS= read -r ssid; IFS= read -r pass
killall wpa_supplicant udhcpc 2>/dev/null
wpa_passphrase "$ssid" "$pass" > /tmp/w.conf || exit 1
ip link set wlan0 up
wpa_supplicant -B -D nl80211 -i wlan0 -c /tmp/w.conf > /tmp/wpa.log 2>&1
for i in $(seq 1 20); do iw dev wlan0 link | grep -q "Connected to" && break; sleep 1; done
iw dev wlan0 link | head -6
udhcpc -i wlan0 -n -q -t 8 2>&1 | tail -3
ip addr show wlan0 | grep "inet "
ping -c 3 -I wlan0 1.1.1.1 2>&1 | tail -2'
