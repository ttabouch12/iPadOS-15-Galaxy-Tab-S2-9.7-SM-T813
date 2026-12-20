#!/bin/bash
# touch15.dylib for iPadOS 15 (arm64), without Apple's SDK; then drivers/board/touch15_dylib.h, its bytes for board/var_ram.c
set -e
cd "$(dirname "$0")"; O=${O:-/tmp/touch15}; mkdir -p "$O"
clang-20 -target arm64-apple-ios15.0 -Os -Wall -Wno-incompatible-library-redeclaration -ffreestanding -fno-stack-protector -c touch15.c -o "$O/touch15.o"
python3 - "$O" <<'PY'
import subprocess, sys
o = sys.argv[1]
names = [l.split()[-1] for l in subprocess.check_output(['llvm-nm-20', '-u', o + '/touch15.o'], text=True).split('\n') if l]
def tbd(name, path, symbols):
    open(f'{o}/{name}.tbd', 'w').write(f"""--- !tapi-tbd
tbd-version: 4
targets: [ arm64-ios ]
install-name: '{path}'
exports:
  - targets: [ arm64-ios ]
    symbols: [ {', '.join(symbols + (['dyld_stub_binder'] if name == 'libSystem' else []))} ]
...
""")
hid = [n for n in names if n.startswith('_IOHID')]
cf = [n for n in names if n.startswith(('_CF', '_kCF', '___CF'))]
tbd('IOKit', '/System/Library/Frameworks/IOKit.framework/Versions/A/IOKit', hid)
tbd('CoreFoundation', '/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation', cf)
objc = [n for n in names if n.startswith(('_objc_', '_class_', '_sel_', '_method_'))]
tbd('libobjc', '/usr/lib/libobjc.A.dylib', objc)
tbd('libSystem', '/usr/lib/libSystem.B.dylib', [n for n in names if n not in hid + cf + objc])
PY
ld64.lld-20 -arch arm64 -platform_version ios 15.0 15.0 -dylib -adhoc_codesign -install_name /private/var/hakios/touch15.dylib \
  "$O/touch15.o" "$O/IOKit.tbd" "$O/CoreFoundation.tbd" "$O/libobjc.tbd" "$O/libSystem.tbd" -o "$O/touch15.dylib"
python3 - "$O/touch15.dylib" ../../drivers/board/touch15_dylib.h <<'PY'
import sys
b = open(sys.argv[1], 'rb').read(); out = []; at = 0
while at < len(b):                      # (64 bytes at a time, those of zeros left out)
    if any(b[at:at + 64]):
        end = at
        while end < len(b) and any(b[end:end + 64]): end += 64
        out.append((at, b[at:end])); at = end
    else: at += 64
with open(sys.argv[2], 'w') as f:
    f.write('/* Made by userland/touch15/build.sh from touch15.c: the library, without its runs of zeros */\n')
    f.write(f'#define TOUCH15_SIZE {len(b)}\n')
    f.write('static const unsigned char touch15_bytes[] = {\n')
    for _, d in out:
        for i in range(0, len(d), 24): f.write('\t' + ','.join(str(x) for x in d[i:i + 24]) + ',\n')
    f.write('};\nstatic const struct { unsigned at, size; } touch15_pieces[] = {\n')
    for a, d in out: f.write(f'\t{{ {a}, {len(d)} }},\n')
    f.write('};\n')
print(len(b), sum(len(d) for _, d in out))
PY
