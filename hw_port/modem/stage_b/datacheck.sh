#!/bin/sh
# datacheck.sh TAG - read-only snapshot of the ccmni data path (run 16):
# CLDMA/CCIF interrupt counts, the latest CCCI traffic(net) and cldma net lines
# (CCCI debugfs ccci_dump), ccmni counters, routes. Saved to runs/datacheck-TAG-*.log.
# Take one before and one after a ping: rx rising on ch 20/24/28 (CCMNI1/2/3_RX)
# or on a ccmni interface means downlink works; a rising cldma interrupt count
# with no net rx points at the RX dispatch, no cldma interrupts at the hw/irq side.
# Run 19: mdcldma v2 also walks the RX/TX GPD rings and reads EMI MPU violation
# status; MDCLDMA_ARGS="md=1" (or md=2) adds the modem-side CLDMA (opt-in).
HERE=$(dirname "$(readlink -f "$0")")
mkdir -p "$HERE/runs"
f="$HERE/runs/datacheck-${1:-x}-$(TZ=Europe/Kyiv date +%Y%m%d-%H%M%S).log"
{
	echo "== $(TZ=Europe/Kyiv date) tag ${1:-x}"
	echo "== /proc/interrupts (cldma, ccif, ccci)"
	grep -i -E "cldma|ccif|ccci|md1|mddriver" /proc/interrupts
	echo "== ccci_dump: last traffic(net), cldma net, ccmni lines"
	d=/sys/kernel/debug/ccci/ccci_dump
	if [ -r $d ]; then
		timeout 5 cat $d 2>/dev/null > /tmp/.datacheck.$$
		grep "traffic(net)" /tmp/.datacheck.$$ | tail -3
		grep -i "cldma.*net\|net Txq\|net Rxq\|rxq.*cldma" /tmp/.datacheck.$$ | tail -4
		grep -E "ccmni[0-9]+\(" /tmp/.datacheck.$$ | tail -3
		rm -f /tmp/.datacheck.$$
	else
		echo "(no $d)"
	fi
	echo "== dmesg: last ccmni / cldma / remap lines"
	dmesg | grep -i -E "ccmni|cldma|remap ccmni|lhif" | tail -12
	echo "== CLDMA registers (mdcldma.ko, read only, one shot)"
	if [ -e "$HERE/mdcldma.ko" ]; then
		insmod "$HERE/mdcldma.ko" tag=${1:-x} $MDCLDMA_ARGS 2>/dev/null
		dmesg | grep "mdcldma: tag=${1:-x} " | tail -120 | sed 's/^.*mdcldma: //'
	fi
	echo "== ip -s link ccmni0..2"
	for i in 0 1 2; do ip -s link show ccmni$i 2>/dev/null; done
	echo "== ip addr / route"
	ip -br addr | grep ccmni
	ip route | grep -E "ccmni|default"
} 2>&1 | sed -E 's/[0-9]{9,}/<masked>/g' > "$f"
cat "$f"
echo "datacheck: saved $f"
