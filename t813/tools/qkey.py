# qkey.py KEY...: presses keys of the emulated keyboard (power, volumeup, volumedown, home) through QMP
import json, socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect('/tmp/ipqmp'); f = s.makefile('rw')
def ask(**m):
    f.write(json.dumps(m) + '\n'); f.flush()
    while True:
        a = json.loads(f.readline())
        if 'return' in a or 'error' in a: return a
f.readline(); ask(execute='qmp_capabilities')
for k in sys.argv[1:]:
    for down in (True, False):
        a = ask(execute='input-send-event', arguments={'events': [{'type': 'key', 'data': {'down': down, 'key': {'type': 'qcode', 'data': k}}}]})
        time.sleep(0.2)
    print(k, a); time.sleep(1)
