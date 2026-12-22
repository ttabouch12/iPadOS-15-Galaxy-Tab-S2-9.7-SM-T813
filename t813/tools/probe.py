# probe.py [secs] [--tap "X:Y:S,..."] [--shot FILE.png] [--name NAME]: a live look at the running tablet (kernel: board/probe.h)
# X:Y in 576x768. Writes logs\probe\NAME.log (the tablet's log) and NAME.csv (a line of numbers a second), prints a summary
# with PASS/FAIL. In --tap, 's' alone as a step takes a picture: "h:0:2,s,102:716:3".
import socket, sys, time, struct, re, os
A = sys.argv[1:]
def opt(n, d=None):
    return A[A.index(n) + 1] if n in A else d
secs = float(A[0]) if A and re.fullmatch(r'[\d.]+', A[0]) else 20
name = opt('--name', time.strftime('%H%M%S')); D = r'D:\ios-port\logs\probe'; os.makedirs(D, exist_ok=True)
T = ('192.168.7.2', 7777)
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8 << 20); s.settimeout(0.05)
W, H = 1024, 768
log = open(os.path.join(D, name + '.log'), 'wb'); rows = []; text = b''; pic = {}
end = time.time() + secs; keep = 0; step = 'rest'; steps = [x for x in (opt('--tap', '') or '').split(',') if x]; at = time.time() + 2
shot = opt('--shot'); shots = 0; want = None
def picture(path):
    from PIL import Image
    b = bytearray(W * H * 2)
    for o, d in pic.items(): b[o:o + len(d)] = d
    im = Image.frombytes('RGB', (W, H), bytes(b), 'raw', 'BGR;16'); im.rotate(270, expand=True).save(path); print('picture', path, len(pic), 'of', W * H * 2 // 1024)
def take(path):
    global want
    pic.clear(); want = [path, time.time() + 2.5, 6]; s.sendto(b'HAKIOS-SHOT', T)
while time.time() < end or steps or want:
    now = time.time()
    if now >= keep: s.sendto(b'HAKIOS-LOG', T); keep = now + 3
    if steps and now >= at and not want:
        x = steps.pop(0)
        if x == 's': shots += 1; take(os.path.join(D, f'{name}_{shots}.png'))
        else:
            step = x; s.sendto(b'HAKIOS-TAP ' + x.encode(), T); p = x.split(':')
            at = now + (float(p[2]) if len(p) > 2 else 1) + (1.6 if len(p) > 3 or p[0] == 'h' else .3); end = max(end, at)
    if want and now > want[1] and len(pic) < W * H * 2 // 1024 and want[2] > 0: want[1] = now + 2.5; want[2] -= 1; s.sendto(b'HAKIOS-SHOT', T)   # (what got lost, from another round)
    if want and (len(pic) >= W * H * 2 // 1024 or now > want[1]): picture(want[0]); want = None
    try: d = s.recv(2048)
    except OSError: continue
    if d[:1] == b'L': log.write(d[1:]); text += d[1:]
    elif d[:1] == b'P': pic[struct.unpack('<I', d[1:5])[0]] = d[5:]
    elif d[:1] == b'S':
        l = d[1:].decode('latin1'); m = re.match(r'fps (\d+) late (\d+) longest (\d+) temp ([\d.]+) a72 (\d+) a53 (\d+) gpu (\d+) gpubusy (\d+) idle (.*?) top ?(.*)', l)
        if m: rows.append((now, step) + m.groups()); print(f'{step:22.22} {l}' if '-q' not in A else '', end='\n' if '-q' not in A else '')
if shot:
    take(shot); e = time.time() + 4
    while time.time() < e and len(pic) < W * H * 2 // 1024:
        try: d = s.recv(2048)
        except OSError: continue
        if d[:1] == b'P': pic[struct.unpack('<I', d[1:5])[0]] = d[5:]
    picture(shot)
log.close()
with open(os.path.join(D, name + '.csv'), 'w') as f:
    f.write('time,step,fps,late,longest,temp,a72,a53,gpu,gpubusy,idle,top\n')
    for r in rows: f.write(','.join(str(x) for x in r) + '\n')
if not rows: print('FAIL: the tablet does not answer (not running, or a kernel without the probe)'); sys.exit(2)
t = text.decode('latin1'); order = []
for r in rows:
    if r[1] not in order: order.append(r[1])
print('\nstep                    fps(best s)  longest  late/s  temp   gpu busy  CPU cores used')
for o in order:
    q = [r for r in rows if r[1] == o]; mv = [r for r in q if int(r[2]) >= 8] or q
    used = sum(700 - sum(int(re.sub(r'\D', '', x)) for x in r[10].split()) for r in q) / 100 / len(q)
    print(f'{o:24.24}{max(int(r[2]) for r in mv):6} {max(int(r[4]) for r in mv):13} {sum(int(r[3]) for r in mv)/len(mv):8.1f} {max(float(r[5]) for r in q):7} {sum(int(r[9]) for r in mv)//len(mv):7}% {used:9.2f}')
cr = sorted(set(re.findall(r'crash (\S+?)\[\d+\] signal \d+', t)))
def say(ok, what): print(('PASS ' if ok else 'FAIL ') + what)
print(); say(not cr, 'no crashes' if not cr else 'crashes: ' + ' '.join(cr))
say(max(float(r[5]) for r in rows) < 80, 'hottest %s C' % max(float(r[5]) for r in rows))
late = [r for r in rows if int(r[2]) >= 8]; bad = sum(int(r[3]) for r in late); al = sum(int(r[2]) for r in late)
say(al == 0 or bad * 20 < al, f'{bad} of {al} frames later than 20 ms')
say('NOT BUILT IN' not in t, 'the Wi-Fi driver is in the kernel (as far as this log goes back)')
