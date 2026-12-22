# wbuild.sh "commit message": the Wi-Fi driver, the kernel, a commit
cd /root/ios/hakios; export XNU_SRC=/root/ios/xnu-12377-hakios PATH=/usr/lib/llvm-20/bin:$PATH XNU_CLANG_DIR=/usr/lib/llvm-20/bin
kernel/assemble.sh --update --discard $XNU_SRC 2>&1 | grep -v 'files updated'
bash kernel/lx/build10.sh 2>&1 | grep -v warning | cut -c1-300 | head -30
bash /mnt/d/ios-port/shim/kbuild.sh 2>&1 | tail -3 | cut -c1-600; grep -aE 'error:|undefined' /root/ios/kbuild_rmi4.log | head
git add -A .; git commit -qm "$1"
