#!/bin/sh
# DRE of the DACs: sets audio.dre, plays silence and reads the DRE registers of both chips over I2C.
. /usr/lib/discfw/kernel.sh
P=$DAC_PCM/status
pass=0 fail=0 pid=
reg() { for a in 0x30 0x32; do i2ctransfer -f -y 3 "w4@$a" "$1" "$2" "$3" 0 r1; done | tr '\n' ' '; }
ptr() { sed -n 's/^hw_ptr *: //p' $P; }
play() { aplay -q -D disc_dac -t raw -f S32_LE -c 2 -r "$1" < /dev/zero 2> /tmp/dre.err & pid=$!; sleep 1.5; }
stop() { kill "$pid" 2> /dev/null; wait "$pid" 2> /dev/null; }
off() {
	stop
	discctl off > /dev/null
	[ "$KERNEL" = mainline ] && { sleep 7; echo "idle: $(cat /sys/bus/i2c/drivers/cs43130/*-00*/power/runtime_status | tr '\n' ' ')"; }
}
dre() { discfw set audio.dre "$1" > /dev/null; sleep 1; }
# 0x0c0056 keeps 0x2f after DRE goes off, until the chip is reset
check() {
	a=$(ptr); sleep 0.3; b=$(ptr)
	en=$(reg 0x0c 0 1) cfg=$(reg 0x0c 0 0x56) lock=$(reg 1 0 0x10) path=$(reg 9 0 3) res=PASS
	[ "$en" = "$2 $2 " ] && [ "$cfg" = "$3 $3 " ] && [ "$lock" = "0x00 0x00 " ] && [ "${b:-0}" -gt "${a:-0}" ] && [ ! -s /tmp/dre.err ] || res=FAIL
	for v in $path; do [ $((v & 3)) = 0 ] || res=FAIL; done
	[ $res = PASS ] && pass=$((pass + 1)) || fail=$((fail + 1))
	echo "$res $1: enable=$en(want $2) config=$cfg(want $3) lock=$lock mute=$path frames=$((${b:-0} - ${a:-0}))"
}

old=$(discfw cfg audio.dre)
[ -n "$(cat $P 2> /dev/null | grep -v closed)" ] && { echo "the DAC is in use"; exit 1; }
trap 'stop; discfw set audio.dre "$old" > /dev/null; rm -f /tmp/dre.err' EXIT
dre 0; off
play 44100; check "off after power-down" 0x00 0x0f
dre 1; check "on during a stream" 0x01 0x2f
stop; play 192000; check "on, new stream at 192 kHz" 0x01 0x2f
dre 0; check "off during a stream" 0x00 0x2f
off; dre 1; play 44100; check "on while powered down" 0x01 0x2f
off; play 96000; check "on after power-down" 0x01 0x2f
# on Linux 7.4 the chip wakes with DRE on, and discd turns it off when it sees the stream
[ "$KERNEL" = mainline ] && cfg=0x2f || cfg=0x0f
off; dre 0; play 44100; check "off while powered down" 0x00 $cfg
echo "RESULT pass=$pass fail=$fail ($KERNEL)"
[ $fail = 0 ]
