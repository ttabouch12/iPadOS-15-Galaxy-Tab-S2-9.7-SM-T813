#!/bin/bash
# libhakios-video15.dylib for iPadOS 15's mediaserverd -> the small image's lib/
set -e
cd "$(dirname "$0")"; export PATH=/root/ios/bin:$PATH
ioscc -O2 -Wall -dynamiclib -install_name /private/var/hakios/libhakios-video15.dylib -framework CoreFoundation -framework CoreMedia \
	-framework CoreVideo -framework VideoToolbox -o /root/ios/gl/out/libhakios-video15.dylib video15.c
# the brightness slider and switch, to the kernel's hw.backlight (components/brightness)
ioscc -O2 -Wall -dynamiclib -install_name /private/var/hakios/libhakios-brightness.dylib -framework CoreFoundation -lobjc \
	-o /root/ios/gl/out/libhakios-brightness.dylib ../../components/brightness/inject_brightness.c
# the audio server's output device, to /dev/hakios-audio (components/audio)
ioscc -O2 -Wall -bundle -framework CoreFoundation -o /root/ios/gl/out/HakiosAudio ../../components/audio/audio_plugin.c
cp ../../components/audio/audio_plugin.plist /root/ios/gl/out/HakiosAudio.plist
# boot-arg stack15=SEC: where the daemons that the interface waits for are themselves waiting
ioscc -O2 -Wall -dynamiclib -install_name /private/var/hakios/libhakios-stack.dylib -o /root/ios/gl/out/libhakios-stack.dylib stack15.c
