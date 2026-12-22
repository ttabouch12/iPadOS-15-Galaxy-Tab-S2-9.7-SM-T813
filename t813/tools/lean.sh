L=/root/ios/xnu-lean
MAKEFLAGS=-k XNU_SRC=$L PATH=/usr/lib/llvm-20/bin:$PATH XNU_CPU_FLAGS="-DHAKIOS_GIC_V2=1 -mtune=cortex-a72" XNU_CLANG_DIR=/usr/lib/llvm-20/bin DARWIN_SDK=/root/ios/sdks/iPhoneOS16.5.sdk timeout 560 bash /root/ios/build_lean.sh > /root/ios/lean.log 2>&1
grep -a "error[: ]" /root/ios/lean.log | grep -v "MIG\|generated\|Error" | cut -c1-240 | sort | uniq -c | sort -rn | head -30; ls -laL $L/BUILD/obj/mach.development.bcm2837; date
n=$(/usr/lib/llvm-20/bin/llvm-nm $L/BUILD/obj/mach.development.bcm2837 | grep -c ath10k); echo "wifi driver symbols: $n"
[ "$n" -gt 100 ] || { echo "error: LEAN KERNEL WITHOUT WI-FI, removed"; rm -f $L/BUILD/obj/mach.development.bcm2837; exit 6; }
