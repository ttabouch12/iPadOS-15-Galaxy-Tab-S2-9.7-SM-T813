# the graphics library: build, its name, into the image (glbuild.sh)
set -e
export PATH=/root/ios/bin:$PATH; cd /root/ios/gl/m25
ninja -C buildlto src/gallium/targets/osmesa/libOSMesa.8.dylib | tail -1 | cut -c1-200
cp buildlto/src/gallium/targets/osmesa/libOSMesa.8.dylib /root/ios/gl/out/; llvm-install-name-tool-20 -id /private/var/hakios/libOSMesa.8.dylib /root/ios/gl/out/libOSMesa.8.dylib
bash /mnt/d/ios-port/shim/glbuild.sh 2>&1 | tail -2
