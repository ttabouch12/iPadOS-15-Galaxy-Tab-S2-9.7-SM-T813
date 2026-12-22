# mkvar.py: artifacts/var-apfs.tmpl (tools/apfs/mkvarapfs.py OUT 2097147 MKAPFS) -> var*.bin and mkvar.sh, for TWRP.
# 8 GB, not more: up to 47 GB the format allows one node for the internal pool's free queue, and with over some 100 chunks
# (12 GB) apfs_w_queues_full() asks for a commit after every change (22.12: 37 commits a second, the home screen never came).
import struct
A='/mnt/d/ios-port/artifacts/'; d=open(A+'var-apfs.tmpl','rb').read()
m,v,bs,bl,n,_,h=struct.unpack_from('<8sIIQIIQ',d,0); runs=[struct.unpack_from('<QQ',d,40+16*i) for i in range(n)]; at=40+16*n; out=[]
assert 2097152+bl <= 25653228//4
for i,(s,c) in enumerate(runs):
    open(A+'var%d.bin'%i,'wb').write(d[at:at+c*4096]); at+=c*4096
    out.append('dd if=/tmp/var%d.bin of=/dev/block/mmcblk0p39 bs=4096 seek=%d conv=notrunc 2>/dev/null'%(i,2097152+s))
print(runs,bl)
open('/mnt/d/ios-port/shim/mkvar.sh','w',newline='\n').write('# the empty data volume, 8 GB into userdata (p39): run in TWRP with var*.bin in /tmp. ERASES iPadOS\'s settings and data\nset -e\n'+'\n'.join(out)+'\nsync\ndd if=/dev/block/mmcblk0p39 bs=4096 skip=2097152 count=1 2>/dev/null | hexdump -C | sed -n 3p\n')
