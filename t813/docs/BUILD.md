# Building and running

These are the steps used here, on Windows with WSL (Ubuntu, clang and ld64.lld 20). The scripts carry the paths of that machine
(`D:\ios-port`, `/root/ios`), so expect to change them. Nobody has yet repeated this from a fresh copy.

## You need

- Galaxy Tab S2 9.7 Wi-Fi (SM-T813) with TWRP in the recovery partition, and a backup of your data
- the files from Apple and from your own tablet: [FILES.md](FILES.md) says which, where to get them, and where each one goes

## Kernel

The tablet's cores are ARMv8.0 with a GICv2, and both have to be said:

    XNU_CPU_FLAGS="-DHAKIOS_GIC_V2=1" XNU_CLANG_DIR=/usr/lib/llvm-20/bin DARWIN_SDK=... kernel/build.sh

`t813/tools/wbuild.sh` does it with the Wi-Fi driver (`kernel/lx/build10.sh`) and commits. After a change to XNU's own files, run
`kernel/export.sh` first: the next `assemble.sh --discard` drops what was not exported.

**Lean kernel.** The same tree without Apple's development checks (`mach_assert`, `dtrace`, `lock_stats` and more):
`lean-kernel.diff`, `build_lean.sh`, `lean.sh`. Use this one: opening Safari ends the other in an assertion. `lean.sh` refuses a kernel
without the Wi-Fi driver, because one was built that way by mistake.

## Graphics library

Mesa 26.1.8 with the changes in `t813/mesa-patches` (`mesabuild.sh`), then `glbuild.sh` for `userland/userland/src/eagl.c`, CoreAnimation's
OpenGL ES. `mkimg.sh` packs both libraries and the firmware into `gl.img`, the small image that goes along with the kernel.

## Onto the tablet

`home.ps1` builds the boot image, takes the tablet to TWRP over USB, writes `boot` and starts it. `mkvar.py` and `mkvar.sh` make the data
volume in userdata once: **this erases Android's data**. Nothing else on the internal storage is written.

Before running, replace `YOUR_SERIAL` (adb) and the example address `02:00:00:00:00:01` (your tablet's Wi-Fi MAC). Type the Wi-Fi password in
iPadOS's own Settings.

Boot arguments in use:

    fb_flip_t813=1 fb_native=2 glblit=0 venus_boot=1 usb_net=1 wifi_sdio=8 wifi_mac=... applog=0 park_small=1 a72=94
    glenv=HAKIOS_TC=1 var_apfs=1 apfs_lazy=1 snd=1 sensors=2 sd_files=1 staged_apps=1 t813_wdt=20

## Tests

`tests.ps1 list` shows the numbered tests. Each builds an image, runs for a set time, goes back to TWRP and fetches the log from
`/sys/fs/pstore/console-ramoops-0`. A hard reset loses that log. For a look without a restart, use the [probe](PROBE.md).
