import sys,re,glob,os,subprocess,bisect,pickle,collections
f=sys.argv[1] if len(sys.argv)>1 else max(glob.glob('/mnt/d/ios-port/logs/tests/t28_*.txt'),key=os.path.getmtime)
L=open(f,encoding='latin1').read().splitlines(); e=[i for i,l in enumerate(L) if re.match(r'dprof: \S+: \d+ samples',l)]; HD=L; cnt=[int(re.search(r'(\d+) samples',L[i])[1]) for i in e]; j=int(sys.argv[2]) if len(sys.argv)>2 else max(range(len(e)),key=lambda i:cnt[i] if i>=len(e)-3 else 0); print('sections',cnt,'taken',j); L2=L[e[j]:(e[j+1] if j+1<len(e) else len(L))]
def nm(p):
    r=[]
    for l in subprocess.run(['llvm-nm-20','-n',p],capture_output=True,text=True).stdout.splitlines():
        a=l.split()
        if len(a)==3 and a[1] in 'tTsS': r.append((int(a[0],16),a[2]))
    return sorted(r)
imgs={}
slide=0
for l in L:
    m=re.match(r'dprof: image (0x\w+) (\S+)',l)
    if m: imgs[int(m[1],16)]=os.path.basename(m[2])
    m=re.search(r'shared cache at \S+ slide (0x\w+)',l)
    if m: slide=int(m[1],16)
K='/root/ios/xnu-12377-hakios/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped'
kn=nm(K); gl=nm('/root/ios/gl/out/libhakios-gl.dylib')
mesa=glob.glob('/root/ios/gl/m25/buildlto/src/gallium/targets/osmesa/libOSMesa.8.dylib'); mn=nm(mesa[0] if mesa else '/root/ios/gl/out/libOSMesa.8.dylib')
mn=nm('/root/ios/gl/out/libOSMesa.8.dylib')
if len(mn)<2000:
    mn=[]
    for l in open('/root/ios/gl/osmesal.map',errors='replace'):
        m=re.match(r'0x([0-9A-Fa-f]+)\s+0x[0-9A-Fa-f]+\s+\[\s*\d+\] (_\S+)',l)
        if m: mn.append((int(m[1],16),m[2]))
    mn.sort()
c=dict(pickle.load(open('/root/ios/names.pkl','rb'))); c.update(pickle.load(open('/root/ios/lsym_qc.pkl','rb'))); cn=sorted(c.items())
ib=sorted(imgs)
def look(t,a):
    i=bisect.bisect_right(t,(a,'~'))-1
    return t[i][1] if i>=0 else '?'
def name(a):
    if a>=0xfffffff000000000: return 'K '+look(kn,a)
    if 0x180000000<=a-slide<0x210000000 and a>=0x180000000: return 'C '+look(cn,a-slide)
    i=bisect.bisect_right(ib,a)-1
    if i<0: return '?'
    n=imgs[ib[i]];o=a-ib[i]
    if 'OSMesa' in n: return 'M '+look(mn,o)
    if 'hakios-gl' in n: return 'G '+look(gl,o)
    return n
T={x:collections.Counter() for x in 'ulkc'}
for l in L2:
    m=re.match(r'dprof: ([ulkc]) (0x\w+) (\d+)$',l)
    if m: T[m[1]][name(int(m[2],16))]+=int(m[3])
for x,n in (('u','user self'),('l','user callers'),('k','kernel self'),('c','kernel callers')):
    s=sum(T[x].values()); print('==',n,s); 
    if x in 'uk':
        g=collections.Counter()
        for k,v in T[x].items(): g[k[0]]+=v
        print(dict(g))
    for k,v in T[x].most_common(26): print(f'{100*v/s:5.1f}% {k[:120]}')
