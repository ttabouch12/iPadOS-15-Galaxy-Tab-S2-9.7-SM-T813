import sys,re,subprocess,bisect,collections,glob,os
f=sys.argv[1]; K='/root/ios/xnu-lean/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped'
s=sorted((int(l.split()[0],16),l.split()[2]) for l in subprocess.run(['llvm-nm-20','-n',K],capture_output=True,text=True).stdout.splitlines() if len(l.split())==3 and l.split()[1] in 'tTsS')
ad=[a for a,_ in s]
L=open(f,encoding='latin1').read().splitlines(); e=[i for i,l in enumerate(L) if re.match(r'dprof: \S+: \d+ samples',l)]
print([L[i][:90] for i in e[-6:]])
for j in (int(x) for x in sys.argv[2:]):
    a=e[j]; b=e[j+1] if j+1<len(e) and j!=-1 else len(L); S=collections.Counter(); C=collections.Counter()
    for l in L[a:b]:
        m=re.match(r'dprof: ([kc]) (0x\w+) (\d+)',l)
        if m:
            n=s[bisect.bisect_right(ad,int(m[2],16))-1][1]; (S if m[1]=='k' else C)[n]+=int(m[3])
    for t,c in (('self',S),('callers',C)):
        T=sum(c.values()) or 1; print('==',j,t,T); print('\n'.join(' %5.1f%% %s'%(100*v/T,n) for n,v in c.most_common(28)))
