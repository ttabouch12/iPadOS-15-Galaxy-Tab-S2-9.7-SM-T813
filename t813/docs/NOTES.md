# Hardware map, findings, next steps

State of 22 December 2026, 20:18.

## Hardware

| Part | Where |
|---|---|
| Cores | 4 x A53 (MPIDR 0x0-0x3), 4 x A72 (0x100-0x103), ARMv8.0, 4 KB pages only. One core is kept for the display's refresher |
| Interrupts | GICv2, distributor 0xb000000, processor side 0xb002000 |
| Panel | 2048 x 1536 lying on its side, two DSI halves in command mode. MDP5: RGB0 0x1a15000, RGB1 0x1a17000, CTL0 0x1a02000 |
| GPU | Adreno 510, 256 KB GMEM, 480 MHz at 1.02 V. 600 MHz runs at 1.145 V and gained nothing |
| A72 clocks | 800 / 1382 / 1612 / 1804 MHz |
| A53 clocks | 800 MHz at 1.05 V, 1305 MHz at 1.145 V |
| Touch | Synaptics RMI4, I2C 0x20 |
| Charger, fuel gauge | SM5703, gpio 18/19 at 0x49, gpio 118/117 at 0x71. Float voltage 4350 mV |
| Wi-Fi, Bluetooth | QCA6174, SDIO on SDHC3 (0x7a24900), firmware WLAN.RMH.4.4.1-00174 |
| USB | ChipIdea, 0x78db000, full speed only so far |
| Sound | RT5659, gpio 22/23 at 0x1b, reset gpio 144, quaternary MI2S, through the audio DSP (TrustZone PAS id 1) |
| Video | Venus, TrustZone PAS id 9 |
| Light, motion | CS5032 on gpio 141/139, LSM6DS3 on gpio 136/137 |
| Recents, Back | TC350K, gpio 6/7 at 0x20 |

Samsung's kernel in TWRP is a good reference: start a part there, then read its registers.

## Findings worth keeping

- **Safari's page process died of SIGILL.** iOS's `sys_icache_invalidate()` cleans no data cache, and an A53 or A72 needs that.
  Cache instructions of programs are trapped and done in full (`a64emu.c`, `hakios_user_cache()`).
- **Frozen a few seconds after joining Wi-Fi.** `linuxkpi_kfree_skb()` ignored `skb_get()`, and ath10k holds each frame twice.
- **Torn frames with Mesa's own thread.** A fence wait of no time came back before the thread had submitted.
- **Control Center's coloured tiles.** CoreAnimation has no shader for some filter functions, `eagl.c` draws them.
- **Stutter under the finger.** Touch samples and refreshes were out of step. One position per refresh, interpolated, brought the longest
  gap in Settings from 66 ms to about 20 ms.
- **Reset at 105 C.** The firmware does it without a word. What remains in the log is "Non-monotonic time", which looks like a kernel fault.
- **Heavy frames are bound by the processor.** About 110 draws at 180 us each. More GPU clock does not help.

## What the first probe runs showed

- **After a start**, all seven cores work for minutes: `aggregated`, `duetexpertd`, `mobileassetd`, `dasd`, `homed`, `siriinferenced`,
  `softwareupdateservicesd` and others. This is the heat of the first minutes.
- **At rest on the home screen**, the A53s are idle and the A72s share about one core of work: the window server at 11 to 16 % for the clock
  widget's hand, the rest in kernel threads for Wi-Fi, sound and three without a name. 62 to 68 C.
- **The SD and eMMC driver** turned in a loop while waiting. It now gives the processor away.

## Measured since

- **Switching off background services works.** `aggregated`, `duetexpertd`, `mobileassetd`, `homed` and the others no longer start. The first
  minutes still reach 90 to 92 C, now from SpringBoard and the widgets.
- **Low resolution brings nothing.** `fbscale=1 glup=1` draws at 1024 x 768 and the GPU enlarges it. Opening and closing Settings ran at 20 to
  36 fps, against 20 to 30 at full size, with the same heat at rest. iPadOS keeps its scale of 2, so icons and widgets overlap. The
  processor is the limit, not the pixels.
- **The wallpaper is black** with this build, at both sizes. The likely cause is `pairs()` in `userland/touch15/touch15.c`: `SBRendererService` no
  longer ends with an exception, but seems to deliver an empty picture.

## Next

1. Take `pairs()` out and see whether the wallpaper comes back.
2. Settings: `CIContext initWithOptions:` still goes to OpenGL ES with `software_renderer` set, and
   `CI::GLContext::init()` calls through an empty table.
3. Opening and closing apps: cost of each draw call in the window server.
4. Name the three kernel threads that work at rest, and find why `refresh_rest` does not take effect.
5. The Wi-Fi sign. `isPrimaryInterface` alone was not enough.
6. Control Center's panels, the keyboard's black square, the white photo widget.
7. Then Bluetooth, the microphone, sleep, and a permanent installation: the image now goes back to TWRP after 12 hours.
