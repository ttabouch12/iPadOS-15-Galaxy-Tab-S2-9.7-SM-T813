# The live probe

A look at the running tablet from the computer on its USB cable. The kernel's side is `drivers/board/probe.h`, the computer's is
`t813/tools/probe.py`. The tablet has to run with boot-arg `usb_net=1`.

    python probe.py 20                                  20 seconds of numbers and log
    python probe.py 5 --tap "h:0:2,s,480:725:7,s"       home button, picture, tap, picture
    python probe.py 5 --shot now.png                    a picture at the end

Steps of `--tap`, in the coordinates of a 576 x 768 picture:

| Step | Meaning |
|---|---|
| `X:Y:S` | a tap, then S seconds |
| `X:Y:S:X1:Y1` | a swipe |
| `h:0:S` | the home button |
| `s` | a picture |

Each second gives: frames, frames over 20 ms, longest gap, temperature, clocks, idle time of each core (`B` marks the A72s) and the programs
that used the processors. Kernel threads start with `k:`. The end is a table per step and PASS or FAIL for crashes, heat, late frames and the
Wi-Fi driver.

Limits:

- `gpubusy` has always read 0 so far, also while the GPU was drawing. Do not trust it.
- `fps` counts frames handed to the panel. A line can cover more than one second when the USB thread is late, so a number over 60 is not a rate.
- A picture is copied while the panel may move on, so it can be torn when something moves.
- Datagrams are not acknowledged. Pictures are asked for again until complete, log lines can be lost.
- Anyone on the USB network can send touches. The commands have no password.
