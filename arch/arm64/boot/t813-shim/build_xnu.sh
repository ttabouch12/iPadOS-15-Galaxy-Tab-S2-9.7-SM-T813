set -e
H=/root/ios/hakios; B=$H/arch/arm64/boot; W=/root/ios/t813; S=/mnt/d/ios-port/shim
mkdir -p $W
grep -q '#ifndef PAYLOAD_BASE' $B/src/conventions.h || sed -i 's/^#define PAYLOAD_BASE\(.*\)$/#ifndef PAYLOAD_BASE\n#define PAYLOAD_BASE\1\n#endif/' $B/src/conventions.h
grep -n -A2 'ifndef PAYLOAD_BASE' $B/src/conventions.h | head -3
cd $B && IDENTITY=/root/ios/dt/DeviceTree.j81ap.im4p IDENTITY_SCREEN=1536x2048x2 LOADER_CFLAGS="-mstrict-align -DPAYLOAD_BASE=0x24000000ULL" LOADER_OUT=$W ./build.sh 2>&1 | grep -vE '^\s*$' | tail -6
grep -m1 IDENTITY_PLATFORM_NAME $B/identity.h
python3 $B/mkpayload.py -o $W/payload.bin kernel=/mnt/d/ios-port/artifacts/mach.development.bcm2837.t813 ramdisk=/mnt/d/ios-port/artifacts/root_osk.img --cmdline "-v rd=${RD:-md0} cpus=${CPUS:-1} allow_legacy_mach_msg=1 ipc_legacy=1 panic_stackshot=0 ephemeral=1 fb_turn=1 var_ram=1 launchd_unsecure_cache=1 touchscreen=1 gpio_keys=1 sd=1 ${EMMC:+emmc_first=9764864 emmc_sectors=51306456 }rmi4_trace=1 ${ARGS:-}${ARGS:+ }ramlog=0x40440000"
ls -la $W/payload.bin $W/loader.efi | awk '{print $5, $9}'
cd $W && cp $S/start.S $S/blobs.S $S/shim.c $S/font8x8_basic.h $S/link.ld . && cp $B/efi.h .
F="--target=aarch64-none-elf -ffreestanding -fno-builtin -nostdlib -mgeneral-regs-only -mstrict-align -O2 -fno-pic -fno-pie -Wall -Wno-unused-parameter -Wno-unused-function"
clang-20 $F -c start.S -o start.o && clang-20 $F -c blobs.S -o blobs.o && clang-20 $F -c shim.c -o shim.o
ld.lld-20 -T link.ld -nostdlib start.o shim.o blobs.o -o shim.elf
llvm-objcopy-20 -O binary shim.elf shim.bin
llvm-nm-20 shim.elf | grep -E ' (_start|shim_main|kick_entry|kick_frames|loader_efi|payload_bin|__bss_start|__bss_end|_image_end|stack_top)$'
python3 $S/mkboot_shim.py /mnt/d/ios-port/artifacts/boot_backup_b15.img shim.bin $S/boot_xnu.img