#!/bin/sh
# Offline check of tools/camera-test: runs it with stand-ins for media-ctl and v4l2-ctl that
# only log their arguments, once in a media graph with the "csi2-mux" entity and once without,
# and compares the commands issued. It checks the order of the commands, nothing about hardware.
# Run anywhere: sh tools/test_camera_test_mux.sh   (prints PASS/FAIL lines, exit 0 = all passed)
HERE="$(cd "$(dirname "$0")" && pwd)"
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
mkdir "$T/bin"
cat > "$T/bin/media-ctl" <<'EOT'
#!/bin/sh
# -e NAME: print a device node if the entity "exists"; everything else: log
if [ "$3" = -e ]; then
	case "$4" in
	csi2-mux) [ "$HAVE_MUX" = 1 ] && echo /dev/null || echo "Entity '$4' not found" ;;
	*) echo /dev/null ;;
	esac
	exit 0
fi
shift 2; echo "media-ctl $*" >> "$LOG"
EOT
cat > "$T/bin/v4l2-ctl" <<'EOT'
#!/bin/sh
case "$*" in *--get-fmt-video*) echo "	Bytes per Line     : 5264" ;; esac
exit 0
EOT
printf '#!/bin/sh\nshift; exec "$@"\n' > "$T/bin/timeout"
chmod +x "$T/bin/"*
rc=0
check() { # name, expected file
	if diff -u "$2" "$T/log" > "$T/diff"; then echo "PASS  $1"; else echo "FAIL  $1"; cat "$T/diff"; rc=1; fi
}
runit() { # camera, HAVE_MUX
	rm -f "$T/log"
	LOG="$T/log" HAVE_MUX=$2 PATH="$T/bin:$PATH" sh "$HERE/camera-test" $1 1 2 none > "$T/out" 2>&1
}

cat > "$T/want" <<'EOT'
media-ctl -V "s5k4h7 2-002d":0 [fmt:SGRBG10_1X10/3264x2448]
media-ctl -l "ov13b10_merlin 4-0036":0 -> "csi2-mux":0 [0]
media-ctl -l "s5k4h7 2-002d":0 -> "csi2-mux":1 [1]
media-ctl -V "csi2-mux":1 [fmt:SGRBG10_1X10/3264x2448]
media-ctl -V "1a040000.csi":2 [fmt:SGRBG10_1X10/3264x2448]
media-ctl -V "1a051000.camsv":0 [fmt:SGRBG10_1X10/3264x2448]
EOT
runit uw 1; check "uw with the mux: front link off, uw link on, mux input format, then seninf and CAMSV" "$T/want"

cat > "$T/want" <<'EOT'
media-ctl -V "ov13b10_merlin 4-0036":0 [fmt:SGRBG10_1X10/4208x3120]
media-ctl -l "s5k4h7 2-002d":0 -> "csi2-mux":1 [0]
media-ctl -l "ov13b10_merlin 4-0036":0 -> "csi2-mux":0 [1]
media-ctl -V "csi2-mux":0 [fmt:SGRBG10_1X10/4208x3120]
media-ctl -V "1a040000.csi":2 [fmt:SGRBG10_1X10/4208x3120]
media-ctl -V "1a051000.camsv":0 [fmt:SGRBG10_1X10/4208x3120]
EOT
runit front 1; check "front with the mux: uw link off, front link on, mux input format" "$T/want"

cat > "$T/want" <<'EOT'
media-ctl -V "ov13b10_merlin 4-0036":0 [fmt:SGRBG10_1X10/4208x3120]
media-ctl -V "1a040000.csi":2 [fmt:SGRBG10_1X10/4208x3120]
media-ctl -V "1a051000.camsv":0 [fmt:SGRBG10_1X10/4208x3120]
EOT
runit front 0; check "front without the mux: the three commands of the installed version, no link command" "$T/want"

cat > "$T/want" <<'EOT'
media-ctl -V "s5kgm1 2-0010":0 [fmt:SGRBG10_1X10/4000x3000]
media-ctl -V "1a040000.csi":1 [fmt:SGRBG10_1X10/4000x3000]
media-ctl -V "1a052000.camsv":0 [fmt:SGRBG10_1X10/4000x3000]
EOT
runit main 1; check "main with the mux in the graph: no mux command" "$T/want"
[ $rc = 0 ] && echo "ALL PASSED" || echo "FAILED"
exit $rc
