# glbuild.sh: eagl.c -> libhakios-gl.dylib -> gl.img
set -e
cd /root/ios/hakios/userland/userland; M=/root/ios/gl/out; export PATH=/root/ios/bin:$PATH
ioscc -O2 -dynamiclib -install_name /hakios/lib/libhakios-gl.dylib -I$M -framework CoreFoundation -framework IOKit -framework IOSurface -lobjc $M/libOSMesa.8.dylib -o /tmp/hgl.dylib src/eagl.c src/gl_osmesa.c 2>&1 | grep -a 'error' | head || true
[ -s /tmp/hgl.dylib ]; cat /root/ios/bin/ioscc | tail -5
cp /tmp/hgl.dylib $M/libhakios-gl.dylib; rm /tmp/hgl.dylib; bash /root/ios/gl/mkimg.sh; ls -la $M/libhakios-gl.dylib