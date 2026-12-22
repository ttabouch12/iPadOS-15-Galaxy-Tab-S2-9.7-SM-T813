import re,glob,os,sys,collections
f=sys.argv[1] if len(sys.argv)>1 else max(glob.glob('/mnt/d/ios-port/logs/tests/t34_*.txt'),key=os.path.getmtime)
L=open(f,encoding='latin1').read()
s={int(a):int(b) for a,b in re.findall(r'tl: s (\d+) at (\d+)',L)}
v={int(m[0]):list(map(int,m[1:])) for m in re.findall(r'tl: v (\d+) ready (\d+) shown (\d+) done (\d+) composed (\d+)',L)}
Y=[tuple(map(int,m)) for m in re.findall(r'tl: y (\d+) due (\d+) late (\d+)',L)]
Q=[(int(b),int(a),int(w)) for a,b,w in re.findall(r'tl: Q (\d+) at (\d+): \d+ buffers, \d+ big, (\d+) words',L)]
q=[(int(c),int(a),int(b)) for a,b,c in re.findall(r'tl: q (\d+) took (\d+) from (\d+)',L)]
p=[int(x) for x in re.findall(r'tl: p \d+ \d+ \d+ \d+ at (\d+)',L)]
print(len(s),'swaps',len(v),'shown',len(Q),'submits',len(q),'gpu',len(Y),'late vsyncs')
Q.sort();q.sort()
ids=sorted(s);prev=None;rows=[]
for a,b in zip(ids,ids[1:]):
    if b!=a+1 or b not in v: continue
    t0,t1=s[a],s[b]
    sub=[x for x in Q if t0<x[0]<=t1+3000]
    fen={x[1] for x in sub}; g=[x for x in q if x[1] in fen]
    rows.append((t1,t1-t0,(sub[0][0]-t0) if sub else -1,(sub[-1][0]-sub[0][0]) if sub else 0,len(sub),sum(x[2] for x in g),v[b][0]-t1,v[b][2]-t1,sum(x[2] for x in sub)))
print('time  swap-to-swap first-submit submits-span n gpu-us ready-after shown-after words')
for r in rows[-90:]: print(*r)
slow=[r for r in rows if r[1]>20000]; ok=[r for r in rows if r[1]<=20000]
for n,x in (('slow',slow),('ok',ok)):
    if x: print(n,len(x),*[round(sum(r[i] for r in x)/len(x)) for i in range(1,9)])
