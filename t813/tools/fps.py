# fps.py [log]: intervals between the display's frames while something moves (glframes=1)
import re,sys
t=open(sys.argv[1] if len(sys.argv)>1 else r'D:\ios-port\logs\runs\last.txt',encoding='latin1').read()
last=None;ts=[]
for m in re.finditer(r'f \d+ at ([\d.]+) s: \d+ draws, \d+ clears; display surface (\d)',t):
    s=m.group(2)
    if s!='0' and s!=last: ts.append(float(m.group(1))); last=s
d=[(b-a)*1000 for a,b in zip(ts,ts[1:])]
mv=sorted(x for x in d if x<95)
print(len(ts),'display frames,',len(mv),'in motion')
if mv: print('interval ms: median %.1f, 90%% %.1f, 99%% %.1f, max %.1f; over 18 ms: %.1f%%; mean fps %.1f'%(mv[len(mv)//2],mv[int(len(mv)*.9)],mv[int(len(mv)*.99)],mv[-1],100*sum(x>18 for x in mv)/len(mv),1000*len(mv)/sum(mv)))