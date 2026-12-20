# Repack the stock boot.img with the t813 shim (raw arm64 Image, gzip) as its kernel; ramdisk, dt.img and the
# Samsung footer are kept, and the header id (SHA1 of each part and its size) is recomputed.
import struct, sys, gzip, hashlib
src, shimbin, out = sys.argv[1:4]
b = open(src, 'rb').read(); shim = open(shimbin, 'rb').read()
hdr = list(struct.unpack_from('<8s10I16s512s32s1024s', b, 0)); ps = hdr[8]
al = lambda n: (n + ps - 1) // ps * ps
ksz, rsz, ssz, dsz = hdr[1], hdr[3], hdr[5], hdr[9]
o = ps; ko = o; o += al(ksz); ro = o; o += al(rsz); so = o; o += al(ssz); do = o; o += al(dsz)
ram, sec, dt, tail = b[ro:ro+rsz], b[so:so+ssz], b[do:do+dsz], b[o:].rstrip(b'\0')
assert shim[0x38:0x3c] == b'ARM\x64', 'not an arm64 Image'
k = gzip.compress(shim, 9, mtime=0)
hdr[1] = len(k)
h = hashlib.sha1()
for part in (k, ram, sec, dt): h.update(part); h.update(struct.pack('<I', len(part)))
hdr[13] = h.digest().ljust(32, b'\0')
pad = lambda x: x + b'\0' * (al(len(x)) - len(x))
img = struct.pack('<8s10I16s512s32s1024s', *hdr).ljust(ps, b'\0') + pad(k) + pad(ram) + pad(sec) + pad(dt) + tail
assert len(img) <= 32 * 1024 * 1024, len(img)
open(out, 'wb').write(img); print('shim', len(shim), 'gz', len(k), 'boot.img', len(img))