import struct,mmap,sys,re,bisect
from capstone import *
D='/root/ios/dsc15/dyld_shared_cache_arm64'
class F:pass
fs=[]
for suf in ['','.1','.2','.3','.4','.5']:
    f=open(D+suf,'rb');m=mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ)
    mo,mc=struct.unpack_from('<II',m,16)
    for i in range(mc):
        a,s,o,mp,ip=struct.unpack_from('<QQQII',m,mo+32*i); fs.append((a,s,o,m))
fs.sort(key=lambda x:x[0])
def at(a):
    for b,s,o,m in fs:
        if b<=a<b+s:return m,o+a-b
def rd(a,n):
    m,o=at(a);return m[o:o+n]
def cstr(a):
    m,o=at(a);return m[o:m.find(b'\0',o)].decode('latin1')
def images():
    f=open(D,'rb').read(1<<20)
    mo=struct.unpack_from('<I',f,16)[0]
    io,ic=struct.unpack_from('<II',f,0x1c0) if mo>0x1c0 else struct.unpack_from('<II',f,0x18)
    r=[]
    for i in range(ic):
        a,t,n,p,_=struct.unpack_from('<QQQII',f,io+32*i); r.append((a,f[p:f.find(b'\0',p)].decode()))
    return r
def macho(h):
    b=rd(h,0x8000);n=struct.unpack_from('<I',b,16)[0];o=32;segs={};ex=None
    for _ in range(n):
        c,s=struct.unpack_from('<II',b,o)
        if c==0x19:
            nm=b[o+8:o+24].rstrip(b'\0').decode();segs[nm]=struct.unpack_from('<QQQQ',b,o+24)
        if c==0x80000033: ex=struct.unpack_from('<II',b,o+8)
        if c in(0x22,0x80000022): 
            e=struct.unpack_from('<II',b,o+40)
            if e[1]:ex=e
        if c==2: st=struct.unpack_from('<IIII',b,o+8); segs['sym']=st
        o+=s
    return segs,ex
def exports(h):
    segs,ex=macho(h);le=segs['__LINKEDIT'];d=rd(le[0]+ex[0]-le[2],ex[1]);r={}
    def ul(p):
        v=s=0
        while 1:
            c=d[p];p+=1;v|=(c&127)<<s;s+=7
            if c<128:return v,p
    st=[(0,'')]
    while st:
        p,n=st.pop();t,p=ul(p);q=p+t
        if t:
            fl,p2=ul(p)
            if not fl&8:
                a,_=ul(p2);r[n]=h+a
            else: r[n]=0
        c=d[q];q+=1
        for _ in range(c):
            e=d.find(b'\0',q);k=d[q:e].decode();q=e+1;o,q=ul(q);st.append((o,n+k))
    return r
A2S=None
def a2s():
    global A2S
    if A2S is None:
        A2S={}
        for h,p in images():
            try:
                for k,v in exports(h).items():
                    if v:A2S[v]=k
            except Exception as e: pass
    return A2S
md=Cs(CS_ARCH_ARM64,CS_MODE_ARM)
def dis(a,n=200,stop=True,names={}):
    out=[];adr={}
    for i in md.disasm(rd(a,n*4),a):
        s=f'{i.address:x} {i.mnemonic} {i.op_str}'
        if i.mnemonic=='adrp':
            r,v=i.op_str.split(', #');adr[r]=int(v,16)
        m=re.match(r'(\w+), (\w+), #(0x[0-9a-f]+|\d+)$',i.op_str)
        if i.mnemonic=='add' and m and m[2] in adr:
            v=adr[m[2]]+int(m[3],0);s+=f'  ; {v:x} '+names.get(v,'')
            try:
                c=cstr(v)
                if 2<len(c)<90 and c.isprintable():s+=' "'+c+'"'
            except Exception:pass
        m=re.match(r'(\w+), \[(\w+), #(0x[0-9a-f]+|\d+)\]$',i.op_str)
        if i.mnemonic=='ldr' and m and m[2] in adr:
            v=adr[m[2]]+int(m[3],0);s+=f'  ; [{v:x}]'
            try:
                q=struct.unpack('<Q',rd(v,8))[0]&0x7ffffffff;q=q if q>=0x180000000 else q+0x180000000;s+=f' -> {q:x} '+names.get(q,'')
            except Exception:pass
        if i.mnemonic in('bl','b') and i.op_str.startswith('#0x'):
            t=int(i.op_str[1:],16);nm=names.get(t)
            if not nm:
                # stub?
                try:
                    j=list(md.disasm(rd(t,16),t))
                    if j[0].mnemonic=='adrp' and j[1].mnemonic=='add': nm=names.get(int(j[0].op_str.split('#')[1],16)+int(j[1].op_str.split('#')[1],16))
                    elif j[0].mnemonic=='adrp' and j[1].mnemonic=='ldr':
                        v=int(j[0].op_str.split('#')[1],16)+int(j[1].op_str.split('#')[1].rstrip(']'),16);q=struct.unpack('<Q',rd(v,8))[0]&0x7ffffffff;q=q if q>=0x180000000 else q+0x180000000;nm=names.get(q)
                except Exception:pass
            if nm:s+='  ; '+nm
        out.append(s)
        if stop and i.mnemonic in('ret',) :break
    return '\n'.join(out)
