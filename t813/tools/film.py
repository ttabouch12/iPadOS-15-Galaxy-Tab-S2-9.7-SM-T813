#!/usr/bin/env python3
# film.py REC OUT.mp4 [transpose]: a recording of rec_card=1 as a 60 fps film; a tick without a new frame shows the last one again
import struct, subprocess, sys
f = open(sys.argv[1], 'rb'); turn = sys.argv[3] if len(sys.argv) > 3 else 'transpose=1'
magic, w, h, n, old = struct.unpack('<8sIIII', f.read(24)); f.read(8)
size = w * h * 3 + 8; assert magic == b'RWREC003' and n
times = []
for i in range(n):
    f.seek(32 + i * size); times.append((struct.unpack('<Q', f.read(8))[0] & ((1 << 40) - 1)) / 1e9)
out = subprocess.Popen(['ffmpeg', '-loglevel', 'error', '-y', '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-s', '%dx%d' % (w, h), '-r', '60', '-i', '-',
    '-vf', turn, '-c:v', 'libx264', '-crf', '18', '-pix_fmt', 'yuv420p', '-movflags', '+faststart', sys.argv[2]], stdin=subprocess.PIPE)
i = 0; last = -1; shown = 0
for tick in range(int(times[-1] * 60) + 1):
    while i + 1 < n and times[i + 1] <= (tick + 0.5) / 60: i += 1
    if i != last:
        f.seek(40 + i * size); data = f.read(size - 8); last = i; shown += 1
    out.stdin.write(data)
out.stdin.close(); out.wait()
gaps = sorted(b - a for a, b in zip(times, times[1:]))
print('%d frames in %.1f s, %d ticks with a new one; median gap %.1f ms, longest %.0f ms' % (n, times[-1], shown, gaps[len(gaps)//2]*1000, gaps[-1]*1000))