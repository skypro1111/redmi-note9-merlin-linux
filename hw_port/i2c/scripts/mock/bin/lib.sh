# shared by the mocks: $M = mock root; MOCK = good | hang | broken
M=${MOCKROOT:?}
seqf=$M/seq; [ -f $seqf ] || echo 0 > $seqf
rec() { # addr w r ret how
	n=$(cat $seqf); echo $((n + 1)) > $seqf
	st=0001; start=0000; [ "$4" = -6 ] && { st=0003; start=0002; }
	[ "$4" = -110 ] && { st=0000; start=0003; }
	line="$5 a=$1 w=$2 r=$3 ctl=00a8/00a8 mask=0129 irqs=1 raw=$st,0000,0000,0000 stat=$st late=0000 start=$start fifo=0001 dbg=0000 err=0000 ret=$4 pre=0000/0000/0000/0001 us=100 irq_us=90 t=1000 #$n"
	echo "$line" >> $M/ringbody
	{ echo "# 11011000.i2c: $((n + 1)) transfers, 0 recoveries; trace=2 recover=0x7f"; tail -128 $M/ringbody; } > $M/dbg/i2c/i2c-${MOCKBUS:-4}/xfer_ring
	tr=$(cat $M/parm/trace)
	if [ "$4" = -110 ]; then
		echo "[ 1.0] i2c-mt6768 11011000.i2c: $line" >> $M/kmsg
		echo "[ 1.0] i2c-mt6768 11011000.i2c: ring fifo a=21 w=0 r=1 ret=-6 #$((n - 1))" >> $M/kmsg
		echo "[ 1.0] i2c-mt6768 11011000.i2c: recover timeout ran=0f/7f ch start,stat,dbg 0003,0080,022e > 0000,0000,0000 > 0000,0000,0000 shadow 0000,0000,0000 > 0000,0000,0000 > 0000,0000,0000" >> $M/kmsg
	elif [ "$4" = -6 ] && [ "$tr" -ge 3 ]; then
		echo "[ 1.0] i2c-mt6768 11011000.i2c: $line" >> $M/kmsg
	elif [ "$tr" -ge 4 ]; then
		echo "[ 1.0] i2c-mt6768 11011000.i2c: $line" >> $M/kmsg
	fi
}

# must_hang <addr hex> <tool>: 0 = this transfer waits 2 s and times out
#  hang      the transfer after a probe of 0x21
#  hang2     the second transfer after a probe of 0x20
#  hangfast  as hang, but only inside one process (i2cdetect)
must_hang() {
	case $MOCK in
	hang | hangfast)
		if [ -e $M/armed ] && [ $1 != 21 ]; then
			rm -f $M/armed
			[ $MOCK = hang ] || [ $2 = i2cdetect ] || return 1
			return 0
		fi
		[ $1 = 21 ] && : > $M/armed
		return 1 ;;
	hang2)
		if [ $1 = 20 ]; then echo 2 > $M/armed; return 1; fi
		c=$(cat $M/armed 2> /dev/null || echo 0)
		[ $c -gt 0 ] || return 1
		c=$((c - 1)); echo $c > $M/armed
		[ $c = 0 ] && return 0
		return 1 ;;
	esac
	return 1
}
