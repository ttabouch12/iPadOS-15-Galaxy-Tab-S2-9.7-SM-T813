# the empty data volume, 8 GB into userdata (p39): run in TWRP with var*.bin in /tmp. ERASES iPadOS's settings and data
set -e
dd if=/tmp/var0.bin of=/dev/block/mmcblk0p39 bs=4096 seek=2097152 conv=notrunc 2>/dev/null
dd if=/tmp/var1.bin of=/dev/block/mmcblk0p39 bs=4096 seek=2103110 conv=notrunc 2>/dev/null
dd if=/tmp/var2.bin of=/dev/block/mmcblk0p39 bs=4096 seek=2103120 conv=notrunc 2>/dev/null
sync
dd if=/dev/block/mmcblk0p39 bs=4096 skip=2097152 count=1 2>/dev/null | hexdump -C | sed -n 3p
