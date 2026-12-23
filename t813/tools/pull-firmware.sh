#!/bin/sh
# pull-firmware.sh: run ON THE TABLET, in TWRP. Collects the firmware this port needs from the tablet's own partitions.
# Reads only: every partition is mounted read-only and nothing on the storage is changed. The files go to /tmp/fw (memory).
#
#   adb push pull-firmware.sh /tmp/ ; adb shell sh /tmp/pull-firmware.sh ; adb pull /tmp/fw .
B=/dev/block/bootdevice/by-name
O=/tmp/fw
M=/tmp/fwm
mkdir -p $O $M
find_into() {   # directory, name to look for, name to save it as
	f=$(find "$1" -type f -name "$2" 2>/dev/null | head -n 1)
	if [ -n "$f" ] && [ ! -f "$O/$3" ]; then
		cp "$f" "$O/$3" && echo "found  $3  ($f)"
	fi
}
for p in apnhlos modem system vendor; do
	[ -e $B/$p ] || continue
	mkdir -p $M/$p
	mount -o ro -t vfat $B/$p $M/$p 2>/dev/null || mount -o ro $B/$p $M/$p 2>/dev/null || { echo "$p: cannot be mounted"; continue; }
	find_into $M/$p a530_pm4.fw a530_pm4.fw
	find_into $M/$p a530_pfp.fw a530_pfp.fw
	find_into $M/$p bdwlan30.bin board.bin
	for f in $(find $M/$p -type f \( -name 'venus-v1.mdt' -o -name 'venus-v1.b[0-9]*' -o -name 'adsp.mdt' -o -name 'adsp.b[0-9]*' \) 2>/dev/null); do
		find_into $M/$p "$(basename $f)" "$(basename $f)"
	done
	umount $M/$p
done
echo
n=$(ls $O | wc -l)
echo "$n files in $O (23 on the tablet this was written on)"
for f in a530_pm4.fw a530_pfp.fw board.bin venus-v1.mdt adsp.mdt; do
	[ -f $O/$f ] || echo "MISSING $f"
done
