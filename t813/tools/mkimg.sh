# gl.img: the two graphics libraries and the Wi-Fi chip's firmware, for the kernel's image
D=/root/ios/gl/image; rm -rf $D; mkdir -p $D/lib $D/fw; cp /root/ios/gl/out/*.dylib /root/ios/gl/out/HakiosAudio* $D/lib/; cp /root/ios/wlanfw/{firmware-sdio-6.bin,board.bin,board-2.bin} /root/ios/wlanfw/venus-v1.* /root/ios/wlanfw/venus-test.vec /root/ios/wlanfw/venus-test2.vec $D/fw/
cp /root/ios/wlanfw/rampatch_00440302.bin /root/ios/wlanfw/nvm_00440302.bin $D/fw/  # Bluetooth (linux-firmware)
cp /root/ios/wlanfw/adsp.* $D/fw/  # the audio DSP, from the tablet itself (not in git)
[ -f /mnt/d/ios-port/wlanfw/network ] && cp /mnt/d/ios-port/wlanfw/network $D/fw/network  # name line, passphrase line (yours, not in git)
cd /root/ios/hakios; python3 tools/apfs/mkapfs.py -z --slack 16 -o /mnt/d/ios-port/artifacts/gl.img hakios=$D 2>&1 | tail -1
