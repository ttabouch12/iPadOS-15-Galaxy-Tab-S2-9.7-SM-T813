# an empty APFS volume over the whole microSD card, in TWRP with sd*.bin in /tmp. ERASES THE CARD
set -e
B=/dev/block/mmcblk1
[ "$(cat /sys/block/mmcblk1/size)" = 122521600 ] || { echo "another card: $(cat /sys/block/mmcblk1/size) sectors"; exit 1; }
dd if=/tmp/sd0.bin of=$B bs=4096 seek=0 conv=notrunc 2>/dev/null
dd if=/tmp/sd1.bin of=$B bs=4096 seek=27953 conv=notrunc 2>/dev/null
dd if=/tmp/sd2.bin of=$B bs=4096 seek=27963 conv=notrunc 2>/dev/null
sync
dd if=$B bs=4096 count=1 2>/dev/null | hexdump -C | sed -n 3p
echo made
