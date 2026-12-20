# cycle.sh "commit message" [CPUS SECONDS "extra args"]: export the tree's edits into the repository, commit, build, boot iPadOS in QEMU
set -e
X=/root/ios/xnu-12377-hakios; cd /root/ios/hakios
kernel/export.sh $X 2>&1 | tail -1; git add -A .; git reset -q root.img 2>/dev/null || true; git commit -qm "$1" || true
bash /mnt/d/ios-port/shim/kbuild.sh || { tail -5 /root/ios/kbuild_rmi4.log; exit 1; }
bash /mnt/d/ios-port/shim/ipad_qemu.sh ${2:-2} ${3:-45} "$4" | tail -1
grep -a -v 'ia key zero\|tl: k\|^ *lr: \|^  \. \|^$' /root/ios/ip15.log | sed -n '/load_init_program: attempting to load \/sbin/,$p' | grep -v 'Kernel UUID\|iBoot\|Paniclog\|Epoch\|  Boot \|  Sleep\|  Wake\|  Calendar\|Zone \|Metadata:\|Bitmaps\|Extra \|fp: 0x\|: Not set\|^CORE\|^  \. \|roots inst\|secure boot\|Memory ID\|Boot session' | cut -c1-230 | head -${5:-90}