# who.py ADDRESS...: image and nearest local symbol of unslid shared cache addresses (hex)
import sys,struct,mmap
sys.path.insert(0,'/root/ios')
from dsc import images
f=open('/root/ios/dsc15/dyld_shared_cache_arm64.symbols','rb');m=mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ)
off,size=struct.unpack_from('<QQ',m,0x48); no,nc,so,ss,eo,ec=struct.unpack_from('<IIIIII',m,off)
im=sorted(images())
for a in sys.argv[1:]:
    a=int(a,16); h,p=[x for x in im if x[0]<=a][-1]; best=None
    for i in range(ec):
        q,s,c=struct.unpack_from('<QII',m,off+eo+16*i)
        if q==h-0x180000000:
            for k in range(s,s+c):
                sx,t,se,de,v=struct.unpack_from('<IBBHQ',m,off+no+16*k)
                if v<=a and v and (best is None or v>best[0]): z=off+so+sx; best=(v,m[z:m.find(b'\0',z)].decode('latin1'))
    print(hex(a),p.split('/')[-1],hex(a-h),best and best[1],best and hex(a-best[0]))
