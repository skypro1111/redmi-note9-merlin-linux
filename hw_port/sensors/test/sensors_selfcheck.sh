#!/bin/sh
# Read-only checks of the sensors that already have a working driver, and of the PMIC registers
# behind the batt_v timeout. Run on the phone as root. Nothing is written anywhere.
# Each block prints what a pass looks like.
HERE="$(cd "$(dirname "$0")" && pwd)"
T="$HERE/../tools"; [ -d "$T" ] || T="$HERE"
iiodev() { f=$(grep -l "^$1\$" /sys/bus/iio/devices/iio:device*/name 2>/dev/null | head -1); [ -n "$f" ] && dirname "$f"; }

echo "== 1. stk3337 light / proximity"
d=$(iiodev stk3337)
if [ -z "$d" ]; then echo "   no IIO device named stk3337 (driver not bound?)"; else
	echo "stk3337 id=$(grep -h '^3e:' /sys/kernel/debug/regmap/1-0047*/registers | cut -d' ' -f2) lux=$(awk -v r="$(cat $d/in_illuminance_raw)" -v s="$(cat $d/in_illuminance_scale)" 'BEGIN{print r*s}') prox=$(cat $d/in_proximity_raw) it=$(cat $d/in_illuminance_integration_time)"
fi
echo "   pass: id=5f; lux = raw * scale follows the light (the live check saw 19..37 in the room at"
echo "         night, expect under 5 when covered and thousands under a lamp);"
echo "         prox rises when a hand covers the top edge of the screen (25..203 seen, by gain)"

echo "== 2. magnetometer, one reading at the data sheet scale"
python3 "$T/mag_cal.py" raw
echo "   pass: three raw values that move when the phone turns; |B| about 150..350 uT here (magnets)"

echo "== 3. ID registers on i2c1: SAR sensor and barometer present or not"
python3 "$T/i2c_id_probe.py" 1

echo "== 4. PMIC registers behind the batt_v (channel 13) timeout (reads only)"
R=$(ls /sys/kernel/debug/regmap/*pwrap*/registers 2>/dev/null | head -1)
dump() {
	[ -n "$R" ] || { echo "   no pwrap regmap in debugfs"; return; }
	for a in 0d08 1208 120a 120c 1260 10c0; do
		printf "   %s  " "$1"; dd if="$R" bs=11 skip=$((0x$a / 2)) count=1 2>/dev/null
	done
}
dump before
d=$(iiodev MT6358)
if [ -z "$d" ]; then echo "   no IIO device named MT6358"; else
	f=$(grep -l '^batt_v$' $d/in_voltage*_label 2>/dev/null | head -1)
	if [ -z "$f" ]; then echo "   no channel labelled batt_v"; else
		echo "   batt_v read: $(cat "${f%_label}_raw" 2>&1)   (Connection timed out = still failing)"
	fi
fi
dump after
echo "   0d08 FGADC_CON0: bit 0 = fuel gauge on (2329 seen)"
echo "   1208 AUXADC_IMP0: bits 5:0 sample count, bit 8 ready flag, bit 15 mode"
echo "   120a AUXADC_IMP1: bits 9:0 period, bit 15 conversion enable"
echo "   120c AUXADC_IMP2: bits 5:0 samples taken, bit 15 count stopped"
echo "   1260 AUXADC_DCM_CON: bits 1:0 impedance clock;  10c0 AUXADC_ADC28: bit 15 result ready"
echo "   seen 2026-12-12: 1208 = 0003, 120a = 0003, 1260 = 02ab (count 3, mode 0, period 3)."
echo "   The vendor kernel sets count 1, mode 1, period 6 (1208 = 8001, 120a = 0006) before it"
echo "   converts. If 120c shows samples taken after the failed read, the conversion runs and only"
echo "   the ready flag or the 32 ms limit is wrong; if it stays 0, it never starts (NOTES.md 4)."
