# The files you need, and where to get them

This repository holds code only. To build and run the port you also need files from Apple, Samsung and Qualcomm. They belong to those
companies, so they are not here. This page says what each file is, where it comes from, how to check it, and where it goes.

**Please do not ask for these files in an issue, and do not post them.** You can get every one of them yourself.

## The short way

    python3 t813/tools/get-files.py files

This downloads everything that can be downloaded, checks each file, and unpacks iPadOS. It then lists what has to come from your own
tablet. For those, with the tablet in TWRP and on USB:

    adb push t813/tools/pull-firmware.sh /tmp/
    adb shell sh /tmp/pull-firmware.sh
    adb pull /tmp/fw .

Put the pulled files into `files/fw`, then look again with `python3 t813/tools/get-files.py files --check`.

`pull-firmware.sh` only reads. It is new and has not been run on a tablet yet: if it misses a file, take it by hand as described below.

## Everything at a glance

| # | What | From | Size | Download? |
|---|---|---|---|---|
| 1 | iPadOS 15.8.8 restore image | Apple | 5.05 GB | yes, automatic |
| 2 | iPhoneOS 16.5 SDK | theos/sdks on GitHub, or Apple's Xcode | | yes, by hand |
| 3 | XNU's source and its build tools | Apple's GitHub | | yes, by `kernel/deps/setup.sh` and the build |
| 4 | Wi-Fi and Bluetooth firmware | linux-firmware | 1.4 MB | yes, automatic |
| 5 | GPU microcode | your tablet | 35 KB | no |
| 6 | Wi-Fi board data | your tablet | 8 KB | no |
| 7 | Video core firmware | your tablet | 1 MB | no |
| 8 | Audio DSP firmware | your tablet | 9 MB | no |
| 9 | A backup of your `boot` partition | your tablet | the partition's size | no |
| 10 | Your tablet's Wi-Fi address | your tablet | | no |
| 11 | TWRP | twrp.me | | yes, by hand |

You need no Apple account, no iPad, no jailbreak and no iPad files such as SHSH blobs or keys.

---

## Apple files

### 1. The iPadOS restore image (IPSW)

| | |
|---|---|
| Version | **iPadOS 15.8.8, build 19H422** |
| Made for | **iPad Air 2, Wi-Fi** (`iPad5,3`, board `j81ap`) |
| File | `iPad_64bit_TouchID_15.8.8_19H422_Restore.ipsw` |
| Size | 5,046,203,202 bytes |
| SHA-256 | `4de5c8c453328205b1e741faae218ee0f7848993334ff77f690c5a64a765a623` |

Download from Apple's own server:

    https://updates.cdn-apple.com/2025FallFCS/fullrestores/122-77369/9704B32E-FACF-4595-93E4-E35EDD25E793/iPad_64bit_TouchID_15.8.8_19H422_Restore.ipsw

If Apple moves it, look up iPad Air 2, 15.8.8 on [ipsw.me](https://ipsw.me/download/iPad5,3/19H422/), which links to Apple. Whatever
the source, compare the SHA-256 before you use the file.

**Use exactly this version.** Several fixes in this port are tied to addresses inside 19H422. Another version of iPadOS will not work
without changes, even another 15.8.x.

An IPSW is a ZIP file. Two things in it are used:

| In the IPSW | Becomes | Used for |
|---|---|---|
| `098-68727-067.dmg` | `rootfs.apfs`, 7,149,191,168 bytes | the iPadOS system, written to the tablet |
| `DeviceTree.j81ap.im4p`, inside `Firmware/all_flash` | the same file | tells iPadOS which iPad it is |

The script finds both by the image's own `BuildManifest.plist`. By hand:

    7z x -tdmg -so 098-68727-067.dmg '*.apfs' > rootfs.apfs

`-tdmg` matters: without it a new 7-Zip opens the file system inside and unpacks 231,484 single files. The result must have this SHA-256:

    4a419175173d0625dc0dd9b416ae110799a099e4d90712147b6853045879d192

The smaller `.dmg` files are Apple's restore tools. You do not need them.

### 2. The iPhoneOS 16.5 SDK

Headers for building the kernel and the libraries. We use `iPhoneOS16.5.sdk` from [theos/sdks](https://github.com/theos/sdks), commit
`0222fd5413cf4b9af096f37b4621afa2688572f7`:

    git clone --depth 1 --filter=blob:none --sparse https://github.com/theos/sdks
    cd sdks && git sparse-checkout set iPhoneOS16.5.sdk

That is a community collection, not Apple's own page. Apple's way is Xcode from [developer.apple.com](https://developer.apple.com/download/all/),
which needs a free Apple account. An SDK from there has not been tried here.

Point the build at it with `DARWIN_SDK=/path/to/iPhoneOS16.5.sdk`.

### 3. XNU's source and its helpers

You do not download these by hand.

- `kernel/assemble.sh` fetches **XNU `xnu-12377.121.6`** from
  [apple-oss-distributions/xnu](https://github.com/apple-oss-distributions/xnu) and refuses any other commit.
- `kernel/deps/setup.sh` fetches libdispatch, libpthread, AvailabilityVersions, the MIG tools and a macOS 13.3 SDK.

---

## Samsung and Qualcomm files

These run inside chips of the tablet: the GPU, the audio processor, the video core, the Wi-Fi radio.

**You do not need Samsung's full firmware package.** The files are already on your tablet, also when it runs LineageOS. Take them from **your
own SM-T813**. The audio and video files are signed, and the tablet's security firmware checks that signature, so files from another model
will probably be refused.

### 4. Wi-Fi and Bluetooth firmware (this part can be downloaded)

From [linux-firmware](https://gitlab.com/kernel-firmware/linux-firmware), byte for byte what we use:

| File | Path there | SHA-256 |
|---|---|---|
| `firmware-sdio-6.bin` | `ath10k/QCA6174/hw3.0/` | `b5fc019e98de2035ae00feb7c7db332c6c417cb763a8007c774cedb2e515eb06` |
| `board-2.bin` | `ath10k/QCA6174/hw3.0/` | `66e83dde1c9af535df1fcd17c72971a96a263357300e921b358d35a353227d60` |
| `rampatch_00440302.bin` | `qca/` | `7ac5eabe5775b8e031c2fd8c74476c8fd56a87d974d4d038aa32b58f542030b1` |
| `nvm_00440302.bin` | `qca/` | `603f4810186aad88229d90ea1e844b5f6f5114dc69346b400995c722e62a8e06` |

Take the file with **`sdio`** in its name. `firmware-6.bin` beside it is for PCIe cards.

### 5 to 8. The files on your tablet

| Save as | Name on the tablet | Partition | Needed for | Without it |
|---|---|---|---|---|
| `a530_pm4.fw`, `a530_pfp.fw` | the same | `system` (vendor firmware) | GPU | no GPU drawing |
| `board.bin` | **`bdwlan30.bin`** | `system` | Wi-Fi tuning for this tablet | Wi-Fi starts with general values, weaker |
| `venus-v1.mdt`, `venus-v1.b00` to `.b04` | the same | `apnhlos` | hardware video decoding | videos decoded by the processor |
| `adsp.mdt`, `adsp.b02` to `.b14` | the same, in `image/` | `modem` (`mmcblk0p33`) | sound | no sound |

Notes that save time:

- `bdwlan30.bin` must be **renamed** to `board.bin`. There is also a `bdwlan30_R01.bin`: that is not the one we use.
- The `.mdt` and all its `.b..` pieces belong together. There is no `adsp.b06` on this tablet, and that is normal.
- The GPU is an Adreno 510, but its files are named `a530`. That is right.
- linux-firmware has the `a530` files as well. Its `a530_pm4.fw` is the same as the tablet's. Its `a530_pfp.fw` is **another version**, not
  tried here, so take both from the tablet.
- The exact folder can differ between Samsung's Android and LineageOS. Search by name if needed.

By hand, in TWRP. The mounts are read-only on purpose:

    adb shell
    mkdir -p /tmp/a /tmp/m /tmp/s /tmp/fw
    mount -o ro -t vfat /dev/block/bootdevice/by-name/apnhlos /tmp/a
    mount -o ro -t vfat /dev/block/bootdevice/by-name/modem   /tmp/m
    mount -o ro         /dev/block/bootdevice/by-name/system  /tmp/s
    find /tmp/a /tmp/m /tmp/s -name 'venus-v1*' -o -name 'adsp.*' -o -name 'a530_*' -o -name 'bdwlan30*'
    # copy what it lists into /tmp/fw, then:
    umount /tmp/a /tmp/m /tmp/s
    exit
    adb pull /tmp/fw .

Checksums of ours, for comparison. Yours may differ with another Samsung version, and may still work:

| File | Size | SHA-256 begins |
|---|---|---|
| `a530_pm4.fw` | 19,572 | `6419f35956ec7307` |
| `a530_pfp.fw` | 15,876 | `ed2c860ae56c5061` |
| `board.bin` | 8,124 | `dfa5ec510c749b06` |
| `venus-v1.mdt` | 37,532 | `bca3f85113359a03` |
| `adsp.mdt` | 38,236 | `088524161382d0e4` |

### 9. A backup of your boot partition

The build takes your tablet's own boot image and replaces the kernel in it. It is also your way back to Android. In TWRP, **before anything
else**:

    adb pull /dev/block/bootdevice/by-name/boot boot_backup.img

Keep a copy somewhere safe. The build expects it as `artifacts/boot_backup_b15.img`. Ours came from LineageOS. Samsung's own boot image has
not been tried.

### 10. Your Wi-Fi address

The Wi-Fi chip needs the address given to it, in boot argument `wifi_mac=`. Find it in Android under Settings > About > Status, or in TWRP
with the `efs` partition mounted read-only, in `wifi/.mac.info`. It is unique to your tablet: do not post it, also not inside a log.

**Never write to `efs`.** It holds data that cannot be replaced.

### Samsung's kernel source

Only for people who write drivers. Samsung publishes it at [opensource.samsung.com](https://opensource.samsung.com): search for `SM-T813`. We also
read [syphyr/android_kernel_samsung_msm8976](https://github.com/syphyr/android_kernel_samsung_msm8976).

---

## TWRP

Needed to install, to read the logs, and to get back. Take the build for **`gts210vewifi`** from
[dl.twrp.me/gts210vewifi](https://dl.twrp.me/gts210vewifi/). The [LineageOS guide for this
tablet](https://wiki.lineageos.org/devices/gts210vewifi/install/) explains how to unlock and flash it.

`gts210wifi`, without the `ve`, is the SM-T810 from 2015. It has another processor, and **nothing in this repository works on it**.

---

## Where each file goes

The scripts still carry the folders of the PC they were written on. Either use the same folders in WSL, or change the paths at the top of the
scripts.

| File | Folder | Read by |
|---|---|---|
| `DeviceTree.j81ap.im4p` | `/root/ios/dt/` | `build_xnu.sh` |
| `iPhoneOS16.5.sdk` | `/root/ios/sdks/` | `kbuild.sh`, `lean.sh` |
| `firmware-sdio-6.bin`, `board.bin`, `board-2.bin`, `rampatch_*`, `nvm_*`, `venus-v1.*`, `adsp.*` | `/root/ios/wlanfw/` | `mkimg.sh`, which makes `gl.img` |
| `a530_pm4.fw`, `a530_pfp.fw` | `D:\ios-port\firmware\` | `build_xnu.sh` |
| `boot_backup_b15.img` | `D:\ios-port\artifacts\` | `mkboot_shim.py` |
| `rootfs.apfs` | the tablet's `userdata` partition | iPadOS itself |

## Writing iPadOS to the tablet

> **This erases everything in Android: apps, photos, internal storage.** Back up first. There is no undo.

`rootfs.apfs` goes to the very start of the `userdata` partition. iPadOS's own data volume starts 8 GB further on (`mkvar.py`, `mkvar.sh`).

**Check your tablet first.** The kernel is told in numbers where that partition lies, and these are the numbers of our 32 GB model:

    adb shell "ls -l /dev/block/bootdevice/by-name/userdata; cat /sys/block/mmcblk0/mmcblk0p39/start /sys/block/mmcblk0/mmcblk0p39/size"

It must say `mmcblk0p39`, `9764864` and `51306456`. **If anything differs, stop.** Put your numbers into `emmc_first=` and `emmc_sectors=` in
`build_xnu.sh`, and your partition into `mkvar.py`. With wrong numbers the kernel would write over another partition.

Android's data must not be in use:

    adb shell "umount /sdcard; umount /data; mount | grep userdata"

The last part must print nothing. The command we used for the next step was not kept. This one should do it from Linux or WSL, but it is **not tested**:

    adb exec-in "dd of=/dev/block/bootdevice/by-name/userdata bs=1048576" < rootfs.apfs

Do not use PowerShell for it: its `<` and `>` damage binary files. Afterwards compare what arrived. Both lines must give the same sum:

    sha256sum rootfs.apfs
    adb shell "dd if=/dev/block/bootdevice/by-name/userdata bs=1048576 count=6818 2>/dev/null | sha256sum"

## Frequent mistakes

| What happens | Why |
|---|---|
| Checksum of the IPSW is wrong | the download broke off. `get-files.py` carries on where it stopped |
| `7z` finds no `.apfs` in the `.dmg` | `-tdmg` is missing, or 7-Zip is too old. We use version 26 |
| `error: no Wi-Fi driver` at the end of the build | `build10.sh` has not run |
| Wi-Fi is weak or finds little | `board.bin` is not your tablet's `bdwlan30.bin` |
| No sound, the log says a file is missing | one of the `adsp.b..` pieces was not copied |
| The tablet returns to TWRP by itself | read `/sys/fs/pstore/console-ramoops-0` before the next start |
| Nothing works on an SM-T810 or T815 | they have another processor |
| It is an SM-T713, T719 or T819 | same chip family as the SM-T813, but never tried |

## May I share a finished image?

No. A finished boot image contains Samsung's and Qualcomm's firmware, and a system image is Apple's. Share code, logs without your Wi-Fi address,
and screenshots without private data.
