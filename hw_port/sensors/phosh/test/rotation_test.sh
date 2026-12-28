#!/bin/sh
# rotation_test.sh - screen rotation and ambient light through iio-sensor-proxy, Redmi Note 9.
#
#   rotation_test.sh check         nobody has to touch the phone. Verifies that iio-sensor-proxy
#                                  answers and reports an accelerometer and a light sensor, and
#                                  prints what it works from (IIO devices, udev properties, mount
#                                  matrix, polling interval). Exit 0 = both sensors seen.
#   rotation_test.sh run [N]       somebody holds the phone. Seven timed steps of N seconds each
#                                  (default 10): flat, portrait, left, right, upside-down, light
#                                  open, light covered. Prints the orientation and tilt changes and
#                                  the light level of each step, PASS or FAIL per step, and at the
#                                  end the mount matrix that fits the readings of this run.
#                                  Exit 0 = every step passed.
#
# Run as root on the phone (monitor-sensor claims the sensors; root is always allowed).
# It changes nothing: it reads sysfs and udev properties and runs monitor-sensor, which is an
# ordinary client of the daemon, like Phosh. Phosh may rotate the screen during "run"; that is
# the same result seen with your own eyes.
#
# What the daemon expects (iio-sensor-proxy 3.7, src/orientation.c:142-163), after the mount
# matrix:  normal = Y is -g,  bottom-up = Y is +g,  left-up = X is +g,  right-up = X is -g,
# face-up = Z is +g.  More in ../NOTES.md.
#
# Offline test of this script: ../offline/run.sh (mocked devices, the real Debian daemon).

MODE="${1:-}"
STEP_S="${2:-10}"
G=9.81
LOG="$(mktemp "${TMPDIR:-/tmp}/rotation_test.XXXXXX")" || exit 2
MON_PID=""
FAILS=0
LIGHT_SAFE=1     # 0: the daemon would poll the light sensor without a pause, so do not claim it

cleanup() {
	[ -n "$MON_PID" ] && kill "$MON_PID" 2>/dev/null
	rm -f "$LOG"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

usage() { sed -n '2,16p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }

# ---------------------------------------------------------------------------------- devices
ACCEL=""; LIGHT=""
find_devices() {
	for d in /sys/bus/iio/devices/iio:device*; do
		[ -e "$d/name" ] || continue
		[ -z "$ACCEL" ] && [ -e "$d/in_accel_x_raw" ] && ACCEL="$d"
		[ -z "$LIGHT" ] && [ -e "$d/in_illuminance_raw" ] && LIGHT="$d"
	done
}

attr() { cat "$1/$2" 2>/dev/null; }

# udev property of a device, empty when unset or when udevadm is missing
prop() {
	command -v udevadm >/dev/null 2>&1 || return 0
	udevadm info -q property -p "$1" 2>/dev/null | sed -n "s/^$2=//p" | head -n 1
}

# The matrix the daemon will use, same order as src/accel-mount-matrix.c:43-96.
MATRIX=""; MATRIX_SRC=""
effective_matrix() {
	MATRIX="$(prop "$ACCEL" ACCEL_MOUNT_MATRIX)"; MATRIX_SRC="udev property ACCEL_MOUNT_MATRIX"
	[ -n "$MATRIX" ] && return
	for f in mount_matrix in_accel_mount_matrix in_mount_matrix; do
		MATRIX="$(attr "$ACCEL" $f)"; MATRIX_SRC="sysfs $f (device tree)"
		[ -n "$MATRIX" ] && return
	done
	MATRIX="1, 0, 0; 0, 1, 0; 0, 0, 1"; MATRIX_SRC="none found: identity"
}

# One accelerometer sample in the chip frame, m/s2: "x y z", or nothing when the raw files cannot
# be read (they return "busy" while the daemon uses the buffer).
raw_once() {
	x="$(attr "$ACCEL" in_accel_x_raw)"; y="$(attr "$ACCEL" in_accel_y_raw)"; z="$(attr "$ACCEL" in_accel_z_raw)"
	s="$(attr "$ACCEL" in_accel_scale)"
	[ -n "$x" ] && [ -n "$y" ] && [ -n "$z" ] || return 1
	awk -v x="$x" -v y="$y" -v z="$z" -v s="${s:-1}" 'BEGIN { printf "%.2f %.2f %.2f\n", x*s, y*s, z*s }'
}

# Mean of 5 samples over about one second.
raw_mean() {
	i=0; acc=""
	while [ $i -lt 5 ]; do
		v="$(raw_once)" || return 1
		acc="$acc$v
"
		i=$((i + 1)); sleep 0.2
	done
	printf '%s' "$acc" | awk '{ x += $1; y += $2; z += $3; n++ } END { printf "%.2f %.2f %.2f\n", x/n, y/n, z/n }'
}

# Orientation and tilt that the daemon's formulas give for a chip-frame vector and a matrix
# (no hysteresis: a fresh decision each time). Prints "orientation tilt".
predict() {
	awk -v v="$1" -v m="$2" -v g="$G" 'BEGIN {
		split(v, a, " "); gsub(/;/, ",", m); n = split(m, e, ",");
		if (n != 9) { print "? ?"; exit }
		x = int((e[1]*a[1] + e[2]*a[2] + e[3]*a[3]) * 256 / g);
		y = int((e[4]*a[1] + e[5]*a[2] + e[6]*a[3]) * 256 / g);
		z = int((e[7]*a[1] + e[8]*a[2] + e[9]*a[3]) * 256 / g);
		d = 57.29578;
		pr = atan2(x, sqrt(y*y + z*z)) * d; lr = atan2(y, sqrt(x*x + z*z)) * d;
		apr = pr < 0 ? -pr : pr; alr = lr < 0 ? -lr : lr;
		o = "undefined";
		if (apr > 35 && alr > 35) o = "undefined";
		else if (apr > 35) o = pr > 0 ? "left-up" : "right-up";
		else if (alr > 35) o = lr > 0 ? "bottom-up" : "normal";
		t = atan2(z, sqrt(x*x + y*y)) * d; at = t < 0 ? -t : t;
		if (at <= 20) tl = "vertical";
		else if (at < 70) tl = t > 0 ? "tilted-up" : "tilted-down";
		else tl = t > 0 ? "face-up" : "face-down";
		print o, tl
	}'
}

describe_devices() {
	echo "--- IIO devices"
	if [ -n "$ACCEL" ]; then
		effective_matrix
		echo "accelerometer : $(attr "$ACCEL" name) at $ACCEL"
		echo "  udev IIO_SENSOR_PROXY_TYPE = $(prop "$ACCEL" IIO_SENSOR_PROXY_TYPE)"
		echo "  udev ACCEL_MOUNT_MATRIX    = $(prop "$ACCEL" ACCEL_MOUNT_MATRIX)"
		echo "  sysfs mount_matrix         = $(attr "$ACCEL" mount_matrix)"
		echo "  matrix the daemon uses     = $MATRIX   [$MATRIX_SRC]"
		echo "  scale $(attr "$ACCEL" in_accel_scale), sampling_frequency $(attr "$ACCEL" sampling_frequency)"
	else
		echo "accelerometer : no IIO device with in_accel_x_raw (IMU modules loaded? hw-up imu)"
	fi
	if [ -n "$LIGHT" ]; then
		it="$(attr "$LIGHT" in_illuminance_integration_time)"
		echo "light sensor  : $(attr "$LIGHT" name) at $LIGHT"
		echo "  udev IIO_SENSOR_PROXY_TYPE = $(prop "$LIGHT" IIO_SENSOR_PROXY_TYPE)"
		echo "  raw $(attr "$LIGHT" in_illuminance_raw) x scale $(attr "$LIGHT" in_illuminance_scale), integration time ${it:-?} s"
		# src/drv-iio-poll-light.c:108: the polling period is the integration time in whole ms
		ms="$(awk -v t="${it:-0.8}" 'BEGIN { printf "%d", t * 1000 }')"
		echo "  daemon polling period      = $ms ms"
		if [ "$ms" -lt 20 ]; then
			LIGHT_SAFE=0
			echo "  WARN: a period under 20 ms makes the daemon read the chip without a pause for as"
			echo "        long as anything claims the light sensor (0 ms = busy loop). This script"
			echo "        will not claim it. See NOTES.md 3 before changing the integration time."
		fi
	else
		echo "light sensor  : no IIO device with in_illuminance_raw"
	fi
}

# ---------------------------------------------------------------------------- monitor-sensor
start_monitor() {
	command -v monitor-sensor >/dev/null 2>&1 || { echo "FAIL: monitor-sensor not found (apt install iio-sensor-proxy)"; exit 1; }
	what="--accel --light"; last='^=== .*light sensor'
	[ $LIGHT_SAFE -eq 1 ] || { what="--accel"; last='^=== .*accelerometer'; }
	if command -v stdbuf >/dev/null 2>&1; then
		LC_ALL=C stdbuf -oL -eL monitor-sensor $what >"$LOG" 2>&1 &
	else
		LC_ALL=C monitor-sensor $what >"$LOG" 2>&1 &
	fi
	MON_PID=$!
	# The initial "===" lines come once the claims returned, i.e. after the first reading.
	i=0
	while [ $i -lt 100 ]; do
		grep -q "$last" "$LOG" && return 0
		kill -0 "$MON_PID" 2>/dev/null || break
		i=$((i + 1)); sleep 0.2
	done
	return 1
}

monitor_failure() {
	echo "--- monitor-sensor output"; sed 's/^/  | /' "$LOG"
	if ! grep -q 'iio-sensor-proxy appeared' "$LOG"; then
		echo "FAIL: the daemon does not answer on D-Bus (net.hadess.SensorProxy)."
		echo "      systemctl status iio-sensor-proxy ; it is started by udev once a device carries"
		echo "      IIO_SENSOR_PROXY_TYPE (rule 80-iio-sensor-proxy.rules); by hand: systemctl start iio-sensor-proxy"
	elif grep -q 'Failed to claim' "$LOG"; then
		echo "FAIL: the daemon refused the claim (polkit). Run as root."
	else
		echo "FAIL: the daemon answers but a claim did not return within 20 s. The claim returns"
		echo "      after the first reading, so the sensor it opened delivers nothing. If the"
		echo "      accelerometer runs in buffer mode (see below), install the rule that forces"
		echo "      polling (udev/81-merlin-sensors.rules) and restart iio-sensor-proxy."
		[ -n "$ACCEL" ] && echo "      accelerometer buffer/enable = $(attr "$ACCEL" buffer/enable)"
	fi
}

# latest values in the log
cur_orient() { sed -n 's/^=== Has accelerometer (orientation: \([a-z-]*\),.*/\1/p; s/^ *Accelerometer orientation changed: //p' "$LOG" | tail -n 1; }
cur_tilt()   { sed -n 's/^=== Has accelerometer (.*tilt: \([a-z-]*\)).*/\1/p; s/^ *Tilt changed: //p' "$LOG" | tail -n 1; }
cur_light()  { sed -n 's/^=== Has ambient light sensor (value: \([0-9.]*\),.*/\1/p; s/^ *Light changed: \([0-9.]*\) .*/\1/p' "$LOG" | tail -n 1 | awk '{ printf "%.1f\n", $1 }'; }

accel_mode() {
	if [ "$(attr "$ACCEL" buffer/enable)" = "1" ]; then
		echo "buffer (chip FIFO and interrupt)"
	else
		echo "polling (in_accel_*_raw every 0.7 s)"
	fi
}

# ------------------------------------------------------------------------------------ check
do_check() {
	find_devices
	describe_devices
	echo "--- daemon"
	command -v systemctl >/dev/null 2>&1 && echo "iio-sensor-proxy.service: $(systemctl is-active iio-sensor-proxy 2>/dev/null)"
	if ! start_monitor; then monitor_failure; echo "RESULT: FAIL"; exit 1; fi
	sleep 2
	sed 's/^/  | /' "$LOG"
	rc=0
	if grep -q '^=== Has accelerometer' "$LOG"; then
		echo "PASS: iio-sensor-proxy has an accelerometer (orientation $(cur_orient), tilt $(cur_tilt))"
		if [ -n "$ACCEL" ]; then
			echo "      daemon reads it by: $(accel_mode)"
			if v="$(raw_mean)"; then
				set -- $(predict "$v" "$MATRIX")
				echo "      chip frame now: $v m/s2; with the matrix above that is orientation $1, tilt $2"
				echo "      (a phone lying screen up gives orientation undefined, tilt face-up: flat is no orientation)"
				[ "$2" = "$(cur_tilt)" ] || echo "      WARN: the daemon says tilt $(cur_tilt), the raw values say $2"
			else
				echo "      raw values not readable now (normal in buffer mode)"
			fi
		fi
	else
		echo "FAIL: iio-sensor-proxy has no accelerometer"
		[ -n "$ACCEL" ] && [ -z "$(prop "$ACCEL" IIO_SENSOR_PROXY_TYPE)" ] && \
			echo "      the IIO device has no IIO_SENSOR_PROXY_TYPE property: udevadm trigger -s iio, then restart the daemon"
		rc=1
	fi
	if [ $LIGHT_SAFE -eq 0 ]; then
		echo "FAIL: light sensor not claimed and not tested: polling period too short (WARN above)"
		command -v busctl >/dev/null 2>&1 && echo "      daemon's HasAmbientLight: $(busctl --system get-property net.hadess.SensorProxy /net/hadess/SensorProxy net.hadess.SensorProxy HasAmbientLight 2>/dev/null)"
		rc=1
	elif grep -q '^=== Has ambient light sensor' "$LOG"; then
		echo "PASS: iio-sensor-proxy has a light sensor ($(cur_light) lux)"
	else
		echo "FAIL: iio-sensor-proxy has no light sensor"
		rc=1
	fi
	[ $rc -eq 0 ] && echo "RESULT: PASS" || echo "RESULT: FAIL"
	exit $rc
}

# -------------------------------------------------------------------------------------- run
# Results per pose, for the matrix fit at the end.
RES=""

# countdown, only on a terminal
tick() { [ -t 1 ] && printf '    %2d s left\r' "$1"; return 0; }

# step <tag> <expected orientation or -> <expected tilt or -> <text...>
step() {
	tag="$1"; want_o="$2"; want_t="$3"; shift 3
	from=$(($(wc -l <"$LOG") + 1))
	echo
	echo ">>> STEP $tag: $*"
	[ "$want_o" != "-" ] && echo "    expected: orientation $want_o"
	[ "$want_t" != "-" ] && echo "    expected: tilt $want_t"
	i=$STEP_S
	while [ $i -gt 2 ]; do tick "$i"; sleep 1; i=$((i - 1)); done
	echo "    hold still             "
	sleep 1
	v="$(raw_mean)" || { v=""; sleep 1; }
	sed -n "$from,\$p" "$LOG" | grep -E 'orientation changed|Tilt changed' | sed 's/^ */    | /'
	o="$(cur_orient)"; t="$(cur_tilt)"; l="$(cur_light)"
	ok=PASS
	[ "$want_o" != "-" ] && [ "$o" != "$want_o" ] && ok=FAIL
	[ "$want_t" != "-" ] && [ "$t" != "$want_t" ] && ok=FAIL
	[ $ok = FAIL ] && FAILS=$((FAILS + 1))
	echo "    $ok $tag: orientation $o, tilt $t, light $l lux${v:+, chip frame $v m/s2}"
	RES="$RES$tag $o ${v:-? ? ?}
"
}

light_step() {
	tag="$1"; shift
	from=$(($(wc -l <"$LOG") + 1))
	echo
	echo ">>> STEP $tag: $*"
	i=$STEP_S
	while [ $i -gt 0 ]; do tick "$i"; sleep 1; i=$((i - 1)); done
	# values of the second half of the step
	sed -n "$from,\$p" "$LOG" | sed -n 's/^ *Light changed: \([0-9.]*\) .*/\1/p' >"$LOG.l"
	n=$(wc -l <"$LOG.l")
	if [ "$n" -gt 0 ]; then
		LVL="$(tail -n $(((n + 1) / 2)) "$LOG.l" | awk '{ s += $1 } END { printf "%.1f", s/NR }')"
	else
		LVL="$(cur_light)"    # no change reported during the step: the level stood still
	fi
	rm -f "$LOG.l"
	echo "    $tag: $LVL lux ($n changes reported)            "
}

# The matrix that makes the four poses come out right, from the chip-frame vectors of this run:
# portrait must give Y = -g, left X = +g (the other two poses confirm), Z row = X row x Y row.
fit_matrix() {
	printf '%s' "$RES" | awk -v cur="$MATRIX" '
	# Which chip axis carries gravity, as "index with sign", 0 if not clear. Upright poses are
	# judged in the X/Y plane of the chip only, so leaning the phone back does not matter (the Z
	# axis is known from FLAT); FLAT is judged on Z.
	function axis(tag, x, y, z,    ax, ay, az) {
		ax = x < 0 ? -x : x; ay = y < 0 ? -y : y; az = z < 0 ? -z : z;
		if (tag == "FLAT") return (az > 7 && ax < 4 && ay < 4) ? (z > 0 ? 3 : -3) : 0;
		if (ax > 3 && ax > 2 * ay) return (x > 0 ? 1 : -1);
		if (ay > 3 && ay > 2 * ax) return (y > 0 ? 2 : -2);
		return 0;
	}
	function row(a, sgn,    r, i, s) {         # unit row for axis code a, multiplied by sgn
		s = (a < 0 ? -1 : 1) * sgn; if (a < 0) a = -a;
		for (i = 1; i <= 3; i++) r = r (i > 1 ? ", " : "") (i == a ? s : 0);
		return r;
	}
	$3 != "?" { ax[$1] = axis($1, $3, $4, $5); have++ }
	{ got[$1] = $2 }
	END {
		if (have < 5) { print "matrix fit: no raw values in this run (buffer mode); judge by the step results."; exit }
		p = ax["PORTRAIT"]; l = ax["LEFT"]; r = ax["RIGHT"]; u = ax["UPSIDE-DOWN"]; f = ax["FLAT"];
		if (!p || !l || !r || !u || p != -u || l != -r || p == l || p == -l) {
			print "matrix fit: the raw vectors of the poses do not form a clean set of axes";
			print "            (codes: flat " f ", portrait " p ", left " l ", right " r ", upside-down " u "):";
			print "            a pose was not reached in time, repeat with a longer step, e.g. run 15.";
			exit
		}
		xr = row(l, 1); yr = row(p, -1);
		split(xr, X, ", "); split(yr, Y, ", ");
		Z[1] = X[2]*Y[3] - X[3]*Y[2]; Z[2] = X[3]*Y[1] - X[1]*Y[3]; Z[3] = X[1]*Y[2] - X[2]*Y[1];
		for (i = 1; i <= 3; i++) if (Z[i] == 0) Z[i] = 0;    # no "-0"
		fit = xr "; " yr "; " Z[1] ", " Z[2] ", " Z[3];
		print "matrix fit from the raw readings of this run:";
		print "    ACCEL_MOUNT_MATRIX=" fit;
		if (!f) print "    note: FLAT gave no clear Z reading, the Z row is the one a rotation implies.";
		zs = f ? (f < 0 ? -1 : 1) * Z[3] : 1;
		if (zs < 0) print "    note: with this matrix a phone lying screen up reads Z = -g (tilt face-down). The chip";
		if (zs < 0) print "          is then mounted mirrored, which a rotation cannot describe; report the raw vectors.";
		c = cur; gsub(/ /, "", c); g = fit; gsub(/ /, "", g);
		bad = (got["PORTRAIT"] != "normal" || got["LEFT"] != "left-up" || got["RIGHT"] != "right-up" || got["UPSIDE-DOWN"] != "bottom-up");
		if (c == g && !bad) print "    = the matrix in use. Nothing to change.";
		else if (c == g) {
			print "    = the matrix configured now, but the daemon did not act on it: it read its matrix";
			print "    before the rule was in place. systemctl restart iio-sensor-proxy, then run again.";
		} else print "    differs from the matrix in use (" cur "): put the fitted one into udev/81-merlin-sensors.rules.";
	}'
}

do_run() {
	find_devices
	describe_devices
	if ! start_monitor; then monitor_failure; echo "RESULT: FAIL"; exit 1; fi
	grep -q '^=== Has accelerometer' "$LOG" || { sed 's/^/  | /' "$LOG"; echo "RESULT: FAIL (no accelerometer in iio-sensor-proxy; run: $0 check)"; exit 1; }
	echo "--- daemon reads the accelerometer by: $(accel_mode)"
	echo "--- $STEP_S s per step. Read each step to the person holding the phone, then wait."
	echo "    The screen faces the person in every step except the first."

	step FLAT - face-up "lay the phone on a table, screen up"
	step PORTRAIT normal - "hold it upright: top edge (earpiece) to the ceiling, screen to your face"
	step LEFT left-up - "turn it like a steering wheel until the LEFT edge points to the ceiling (top edge points to your right)"
	step RIGHT right-up - "turn it the other way until the RIGHT edge points to the ceiling (top edge points to your left)"
	step UPSIDE-DOWN bottom-up - "turn it until the top edge (earpiece) points to the floor"

	if [ $LIGHT_SAFE -eq 0 ]; then
		echo; echo "    FAIL light: not tested, polling period too short (WARN at the top)"; FAILS=$((FAILS + 1))
	elif grep -q '^=== Has ambient light sensor' "$LOG"; then
		light_step LIGHT-OPEN "hold it upright again in normal room light, nothing over the top of the screen"
		open="$LVL"
		light_step LIGHT-COVERED "cover the whole top edge of the screen (earpiece area) with a hand"
		cov="$LVL"
		if awk -v o="$open" -v c="$cov" 'BEGIN { exit !(o >= 5 && c <= o / 2) }'; then
			echo "    PASS light: $open lux open, $cov lux covered"
		elif awk -v o="$open" 'BEGIN { exit !(o < 5) }'; then
			echo "    NOT JUDGED light: only $open lux open; repeat under a lamp"
		else
			echo "    FAIL light: $open lux open, $cov lux covered: the level did not fall to half"
			FAILS=$((FAILS + 1))
		fi
	else
		echo; echo "    FAIL light: iio-sensor-proxy has no light sensor"; FAILS=$((FAILS + 1))
	fi

	echo
	echo "--- summary"
	printf '%s' "$RES" | awk '{ printf "    %-12s orientation %-10s chip frame %s %s %s\n", $1, $2, $3, $4, $5 }'
	fit_matrix
	if [ $FAILS -eq 0 ]; then echo "RESULT: PASS"; exit 0; fi
	echo "RESULT: FAIL ($FAILS steps)"
	echo "  normal and bottom-up swapped, left-up and right-up swapped: the matrix is turned by 180 degrees."
	echo "  left/right taken for normal/bottom-up: it is turned by 90 degrees. The fit above is the cure in both cases."
	exit 1
}

case "$MODE" in
	check) do_check ;;
	run) case "$STEP_S" in ''|*[!0-9]*) usage ;; esac; [ "$STEP_S" -ge 4 ] || STEP_S=4; do_run ;;
	*) usage ;;
esac
