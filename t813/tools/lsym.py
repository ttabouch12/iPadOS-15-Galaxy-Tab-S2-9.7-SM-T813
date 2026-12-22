import sys,struct,mmap,re,pickle,os
P='/root/ios/lsym_qc.pkl'
f=open('/root/ios/dsc15/dyld_shared_cache_arm64.symbols','rb');m=mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ)
if not os.path.exists(P):
    off,size=struct.unpack_from('<QQ',m,0x48)
    no,nc,so,ss,eo,ec=struct.unpack_from('<IIIIII',m,off)
    sys.path.insert(0,'/root/ios')
    from dsc import images
    qc=[h for h,p in images() if p.endswith('/QuartzCore')][0]
    # entries: 64bit dylibOffset
    d={}
    for i in range(ec):
        a,s,c=struct.unpack_from('<QII',m,off+eo+16*i)
        if a==qc-0x180000000:
            for k in range(s,s+c):
                sx,t,se,de,v=struct.unpack_from('<IBBHQ',m,off+no+16*k)
                p=off+so+sx; d[v]=m[p:m.find(b'\0',p)].decode('latin1')
    print(hex(qc),len(d)); pickle.dump(d,open(P,'wb'))
d=pickle.load(open(P,'rb'))
for q in sys.argv[1:]:
    for v,n in sorted(d.items()):
        if re.search(q,n): print(hex(v),n)
