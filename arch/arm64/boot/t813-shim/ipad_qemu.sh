W=/root/ios/ipad15; cd /root/ios/hakios && tar cf - --exclude=.git --exclude=arch/arm64/boot/identity.h . | tar xf - -C /root/ios/hk-qemu
sed -i 's/gic-redist = <0x080A0000>/gic-redist = <0x08010000>/' /root/ios/hk-qemu/arch/arm64/boot/dts/qemu-virt/soc.dtsi
cd /root/ios/hk-qemu; rm -f arch/arm64/boot/identity.h; arch/arm64/boot/build.sh > /tmp/lb.log 2>&1 || tail -5 /tmp/lb.log
QEMU_GIC=2 QEMU_CPU=cortex-a72 QEMU_MEMORY=3G timeout 90 tools/qemu-kernel.sh --cpus ${1:-2} --seconds ${2:-50} --log /root/ios/ip15.log --disk $W/rootfs.apfs --boot-args "rd=rvblk0 allow_legacy_mach_msg=1 ipc_legacy=1 ephemeral=1 var_ram=1 cpus=${1:-2} $3" --until 'XXXX' /mnt/d/ios-port/artifacts/mach.development.bcm2837.t813 2>&1 | tail -3
wc -l /root/ios/ip15.log