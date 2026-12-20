# kernel for the tablet -> artifacts/mach.development.bcm2837.t813 (ARMv8.0 and GICv2: both flags matter)
cd /root/ios/hakios
XNU_CPU_FLAGS="-DHAKIOS_GIC_V2=1" XNU_CLANG_DIR=/usr/lib/llvm-20/bin DARWIN_SDK=/root/ios/sdks/iPhoneOS16.5.sdk kernel/build.sh > /root/ios/kbuild_rmi4.log 2>&1 || { grep -nE 'error' /root/ios/kbuild_rmi4.log | head -20; exit 4; }
cp /root/ios/xnu-12377-hakios/BUILD/obj/mach.development.bcm2837 /mnt/d/ios-port/artifacts/mach.development.bcm2837.t813
echo KERNEL_OK $(date)