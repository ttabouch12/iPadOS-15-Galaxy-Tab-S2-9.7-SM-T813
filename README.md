# iPadOS 15.8.8 on the Samsung Galaxy Tab S2 9.7 (SM-T813)

iPadOS 15.8.8 (19H422, the iPad Air 2 build) running natively on a Galaxy Tab S2 9.7 Wi-Fi: Snapdragon 652 (MSM8976), Adreno 510,
3 GB of RAM. It is not an emulator: Apple's open-source XNU kernel boots on the tablet, with drivers written for its hardware.

**Work in progress. It is not ready for daily use.**

| Home screen | Second page | App Library | Settings |
|---|---|---|---|
| ![Home screen](t813/screenshots/home.png) | ![Second page](t813/screenshots/home-page-2.png) | ![App Library](t813/screenshots/app-library.png) | ![Settings](t813/screenshots/settings.png) |

Taken on the tablet on 22 December 2026, read from the panel's own buffer over USB. The network name is covered. The white square is a known
fault, see below.

This is a port on top of [HakiOS](https://github.com/oosexgang/hakios-xnu-kernel), which makes XNU boot on Qualcomm phones. Its own README is
kept as [README.hakios.md](README.hakios.md). The work for this tablet is the commits after `af2c289`.

## No Apple or Samsung files here

There is no IPSW, system image, firmware or ready-made boot image in this repository, and none will be added. You get them yourself, and it is
explained step by step: **[The files you need, and where to get them](t813/docs/FILES.md)**.

In short:

| From | What | How |
|---|---|---|
| Apple | iPadOS 15.8.8 (19H422) for iPad Air 2, 5 GB | `python3 t813/tools/get-files.py files` downloads, checks and unpacks it |
| linux-firmware | Wi-Fi and Bluetooth firmware | the same script |
| your own tablet | GPU, video, sound and Wi-Fi board files | `t813/tools/pull-firmware.sh`, in TWRP |

You do not need Samsung's firmware package, an Apple account or an iPad.

## What works

"Works" means seen on the tablet. "Untested" means built only.

| Part | State |
|---|---|
| Boot to the home screen, 7 of 8 cores | Works, about 45 s from restart to USB network, then minutes of background work |
| GPU drawing (Adreno 510 through Mesa's freedreno) | Works, with faults listed below |
| Touch, power, volume and home buttons | Work |
| Wi-Fi (QCA6174 over SDIO, ath10k) | Joins WPA2 networks and remembers them |
| USB network (192.168.7.2) | Works |
| Charging and battery percentage | Work |
| Data kept after a restart, on the internal storage | Works |
| H.264 decoding in hardware (Venus) | Works in a test: 60 of 60 pictures of a 720p film, 166 a second. Not tried in Safari |
| Sound (RT5659 through the audio DSP) | A test tone was heard. Sound from iPadOS not confirmed |
| Light and motion sensors | Give readings. Auto-brightness and rotation not confirmed |
| Safari | Its page process no longer crashes at start. A loaded page not confirmed |
| Recents and Back keys, microSD card in Files | Untested by hand |
| Bluetooth | The chip starts, iPadOS does not turn it on |
| Microphone | Not written |
| Cameras, fingerprint | Not planned |

## Known faults

- **Speed.** Settings scrolls at about 60 fps, opening and closing apps runs at 23 to 35 fps.
- **Heat.** About 62 to 68 C at rest, 89 to 91 C in the first minutes after a start. The firmware resets the chip at 105 C, so the kernel
  slows down from 74 C and leaves iPadOS for TWRP at 100 C.
- **Settings crashes** on some pages: CoreImage takes an OpenGL ES path that only the window server has here.
- The Wi-Fi sign is missing from the status bar, although the network is joined.
- The wallpaper is black in the newest build (last commit to `userland/touch15`). The screenshots above are from the build before.
- Control Center's panels are missing. A black square can cover part of the keyboard. The large photo widget stays white.

## Read next

- [The files you need: Apple, Samsung, Qualcomm](t813/docs/FILES.md)
- [Building and running it](t813/docs/BUILD.md)
- [Hardware map, findings and what comes next](t813/docs/NOTES.md)
- [The live probe](t813/docs/PROBE.md): frame rate, heat, processor use, log, touches and screenshots over USB

## Warning

Installing this erases Android's data. It writes the boot and userdata partitions only, and you need TWRP in the recovery partition to get
back. It sets processor voltages and drives the charger. Use it at your own risk, and stay with the tablet while it charges.

## Credits and licences

- [HakiOS](https://github.com/oosexgang/hakios-xnu-kernel) for the kernel port, the loader and the user space tools
- [joranv1/ios-sailfish](https://github.com/joranv1/ios-sailfish) and [MakrSas/ios-topaz](https://github.com/MakrSas/ios-topaz), read for
  comparison
- Mesa (freedreno), Linux and FreeBSD's LinuxKPI

See [NOTICE.md](NOTICE.md) and [LICENSES](LICENSES). XNU is under the Apple Public Source License 2.0. Not affiliated with Apple or Samsung.
