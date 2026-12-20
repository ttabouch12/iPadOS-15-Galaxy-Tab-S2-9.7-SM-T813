# the tablet's kernel in QEMU with a GICv2 and Cortex-A72s: smp_qemu.sh CPUS [SECONDS]
Q=/root/ios/hk-qemu; mkdir -p $Q
cd /root/ios/hakios && tar cf - --exclude=.git --exclude=arch/arm64/boot/identity.h --exclude=root.img . | tar xf - -C $Q
sed -i 's/gic-redist = <0x080A0000>/gic-redist = <0x08010000>/' $Q/arch/arm64/boot/dts/qemu-virt/soc.dtsi
cd $Q; rm -f arch/arm64/boot/identity.h; arch/arm64/boot/build.sh > /tmp/lb.log 2>&1 || tail -5 /tmp/lb.log || tail -5 /tmp/lb.log
QEMU_GIC=2 QEMU_CPU=cortex-a72 QEMU_MEMORY=3G timeout 100 tools/qemu-kernel.sh --cpus $1 --seconds ${2:-40} --log /root/ios/smp$1.log --monitor /tmp/mon$1 --ramdisk /root/ios/root_osk.img --boot-args "rd=md0 cpus=$1" \
  --until 'a shell on the console' --type 'sysctl hw.ncpu\nthreads\n' /mnt/d/ios-port/artifacts/mach.development.bcm2837.t813 2>&1 | tail -5
grep -a -v 'ia key zero' /root/ios/smp$1.log | tail -${3:-30} | cut -c1-200