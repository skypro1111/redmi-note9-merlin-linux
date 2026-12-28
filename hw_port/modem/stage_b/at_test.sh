#!/bin/bash
# at_test.sh [PORT] - read-only AT queries to the modem, after stageb.sh start
# reached READY. PORT defaults to /dev/ttyC0: in the CCCI port table
# (ccci/src/eccci/port/port_cfg.c) ttyC0 is CCCI_UART2 on DATA_AT_CMD_Q, the
# AT command channel rild uses (ttyC1 is the MD logger, ttyC2/3/5/6 other
# channels). The CCCI ports are plain char devices (no termios): one write is
# one packet, replies arrive as packets.
#
# Privacy: only a fixed list of queries is sent; identity commands (CGSN,
# CIMI, CCID, ICCID, EGMR, CNUM, GSN) are never sent, an EXTRA query naming
# one is refused, and every run of 9 or more digits in a reply is masked
# before it is printed or saved (IMEI 15, IMSI 15, ICCID 19-20, MSISDN).
# The raw replies are never written anywhere.
#
# None of these commands changes modem state or starts a transmission;
# AT+COPS? / AT+CREG? only read the registration state.
#   EXTRA="AT+CFUN? AT+EREG?" ./at_test.sh   adds read-only queries (each must end in '?' or '=?')
set -u
PORT="${1:-/dev/ttyC0}"
HERE="$(cd "$(dirname "$0")" && pwd)"
CMDS="ATE0 ATI AT+CGMR AT+CPIN? AT+CSQ AT+CFUN? AT+COPS? AT+CREG? AT+CEREG?"
DENY='CGSN|CIMI|CCID|ICCID|EGMR|CNUM|GSN|EPIN|CLCK|CPWD|ESIMS|CRSM|CSIM'
TMO="${TMO:-3}"

mask() { sed -E 's/[0-9]{9,}/<digits masked>/g'; }
say() { echo "at_test: $*"; }

for c in ${EXTRA:-}; do
	echo "$c" | grep -qiE "$DENY" && { say "RESULT refused why=$c is an identity/PIN/SIM command (never sent)"; exit 1; }
	echo "$c" | grep -qE '^AT\+[A-Z0-9]+(\?|=\?)$' || { say "RESULT refused why=$c is not a read query (AT+X? or AT+X=?)"; exit 1; }
	CMDS="$CMDS $c"
done
[ -c "$PORT" ] || { say "RESULT refused why=$PORT is not a character device (modem not READY / CCCI not loaded?)"; exit 1; }
st=$(cat /sys/kernel/ccci/md_state 2>/dev/null || dmesg | grep -o "md_state[^ ]* [A-Z_]*" | tail -1)
say "modem state: ${st:-unknown} (expect READY)"
pgrep -fa "$PORT" >/dev/null 2>&1 && say "warning: another process has $PORT open; replies may go to it"

mkdir -p "$HERE/runs"
LOG="$HERE/runs/at-$(TZ=Europe/Kyiv date +%Y%m%d-%H%M%S).log"
exec 3<>"$PORT" || { say "RESULT failed why=cannot open $PORT"; exit 1; }
# drop anything queued before (URCs) without printing it raw
while IFS= read -r -t 0.3 line <&3; do :; done

ok=0; bad=0
for c in $CMDS; do
	printf '%s\r' "$c" >&3
	out=""; end=$((SECONDS + TMO))
	while [ $SECONDS -lt $end ]; do
		IFS= read -r -t 1 line <&3 || continue
		line=${line%$'\r'}
		[ -z "$line" ] && continue
		out="$out$line"$'\n'
		case "$line" in OK|ERROR|"+CME ERROR"*|"+CMS ERROR"*|"NO CARRIER") break;; esac
	done
	res=$(printf '%s' "$out" | mask)
	case "$res" in *OK*) ok=$((ok+1));; *) bad=$((bad+1));; esac
	{ echo ">> $c"; printf '%s\n' "${res:-<no reply in ${TMO}s>}" | sed 's/^/   /'; } | tee -a "$LOG"
done
exec 3>&-
sync "$LOG" 2>/dev/null
say "RESULT at_test ok=$ok failed=$bad port=$PORT log=$LOG (digits >= 9 masked)"
