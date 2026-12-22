# fpsk.py [log]: the kernel's "fps:" lines summed: frames while moving
import re,sys
t=open(sys.argv[1] if len(sys.argv)>1 else r'D:\ios-port\logs\runs\last.txt',encoding='latin1').read()
r=[tuple(map(float,m.groups())) for m in re.finditer(r'fps: ([\d.]+): \d+ frames, [\d.]+ a second while moving \((\d+) in (\d+) ms\), longest (\d+) ms, (\d+) over 20 ms, (\d+) over 34',t)]
n=sum(x[1] for x in r); ms=sum(x[2] for x in r)
print('%d seconds, %d frames: %.1f fps while moving; over 20 ms %.0f%%, over 34 ms %.0f%%'%(len(r),n,1000*n/max(ms,1),100*sum(x[4] for x in r)/max(n,1),100*sum(x[5] for x in r)/max(n,1)))
for m in list(re.finditer(r'frames in \d+ ms \(\d+ a second\), (\d+) us each in the driver',t))[-3:]: print(m.group(0))
for m in list(re.finditer(r'adreno5: \d+ submissions, the core has done \d+; (\d+) us',t))[-3:]: print(m.group(0))