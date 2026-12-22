# kq.sh "commit message" [q.sh's arguments]: export, commit, build, boot iPadOS in QEMU
cd /root/ios/hakios; kernel/export.sh /root/ios/xnu-12377-hakios 2>&1 | tail -1; git add -A .; git reset -q root.img 2>/dev/null; git commit -qm "$1"
bash /mnt/d/ios-port/shim/kbuild.sh || { grep -a 'error' /root/ios/kbuild_rmi4.log | head; exit 1; }
shift; bash /mnt/d/ios-port/shim/q.sh "$@"
