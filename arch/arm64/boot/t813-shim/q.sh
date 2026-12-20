# q.sh CPUS SECONDS "ARGS" LINES: iPadOS in QEMU; what came after launchd's last boot task
bash /mnt/d/ios-port/shim/ipad_qemu.sh ${1:-2} ${2:-60} "$3" | tail -1
sed -n '/Doing boot task: launchd_cache_loader/,$p' /root/ios/ip15.log | grep -a -v -e '^$' -e 'tl: k' -e 'lr: ' -e 'neither clean' -e '^  \. ' -e '^minisandbox: request .*allowed' | sed 's/com.apple.xpc.launchd|20..-..-.. //' | cut -c1-${5:-230} | head -${4:-80}
