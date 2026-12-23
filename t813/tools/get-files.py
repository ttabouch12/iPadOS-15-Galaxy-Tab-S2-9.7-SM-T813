#!/usr/bin/env python3
"""get-files.py FOLDER [--ipsw FILE] [--no-unpack] [--check]

Gets every file this port needs that can be downloaded, checks each one's SHA-256, and unpacks iPadOS's system image.
Files that exist only on your own tablet are listed and checked, never downloaded: see docs/FILES.md.

  --ipsw FILE   use a restore image you already have (5 GB) instead of downloading it
  --no-unpack   do not unpack the system image (it takes 7.2 GB)
  --check       download nothing, only say what is there and what is missing

Needs Python 3.8, and 7-Zip (7z, 7zz or 7za) to unpack. Free space: 18 GB, or 13 GB with --ipsw on another disk.
"""
import hashlib, os, plistlib, shutil, subprocess, sys, urllib.request, zipfile

IPSW = 'iPad_64bit_TouchID_15.8.8_19H422_Restore.ipsw'
APPLE = 'https://updates.cdn-apple.com/2025FallFCS/fullrestores/122-77369/9704B32E-FACF-4595-93E4-E35EDD25E793/' + IPSW
IPSW_SHA = '4de5c8c453328205b1e741faae218ee0f7848993334ff77f690c5a64a765a623'
LINUX = 'https://gitlab.com/kernel-firmware/linux-firmware/-/raw/b50f6f2c307df1b7338fae0122ba8fc37df819e7/'
BOARD = 'j81ap'                         # iPad Air 2, Wi-Fi (iPad5,3)
ROOTFS_SIZE = 7149191168
ROOTFS_SHA = '4a419175173d0625dc0dd9b416ae110799a099e4d90712147b6853045879d192'

PUBLIC = [                              # linux-firmware: path there, SHA-256
    ('ath10k/QCA6174/hw3.0/firmware-sdio-6.bin', 'b5fc019e98de2035ae00feb7c7db332c6c417cb763a8007c774cedb2e515eb06'),
    ('ath10k/QCA6174/hw3.0/board-2.bin', '66e83dde1c9af535df1fcd17c72971a96a263357300e921b358d35a353227d60'),
    ('qca/rampatch_00440302.bin', '7ac5eabe5775b8e031c2fd8c74476c8fd56a87d974d4d038aa32b58f542030b1'),
    ('qca/nvm_00440302.bin', '603f4810186aad88229d90ea1e844b5f6f5114dc69346b400995c722e62a8e06'),
]
TABLET = [                              # from your own tablet: name, SHA-256 on ours (yours may differ)
    ('a530_pm4.fw', '6419f35956ec7307af83723fedfba752520bacd8389eda0d0120e185e4cb1d3f'),
    ('a530_pfp.fw', 'ed2c860ae56c5061d630b40cbe0aae6b0c4c4d0422b91b838973fbee66a3b00e'),
    ('board.bin', 'dfa5ec510c749b068ff5ccff08a7213704a474be4f2a10759049f397fd6ddbec'),
    ('venus-v1.mdt', 'bca3f85113359a037864a4d467f99baee69e42407c096c0225843365045ecc6e'),
    ('adsp.mdt', '088524161382d0e4f14dda683d9ec3a8c9ca4d18efca6dc69e4fdad06e119574'),
] + [('venus-v1.b%02d' % i, None) for i in range(5)] + [('adsp.b%02d' % i, None) for i in (2, 3, 4, 5, 7, 8, 9, 10, 11, 12, 13, 14)]


def sha(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for piece in iter(lambda: f.read(1 << 22), b''):
            h.update(piece)
    return h.hexdigest()


def fetch(url, to):
    """into TO.part first, carried on from where it stopped, so a broken download never looks finished"""
    part = to + '.part'
    have = os.path.getsize(part) if os.path.exists(part) else 0
    request = urllib.request.Request(url, headers={'Range': 'bytes=%d-' % have, 'User-Agent': 'get-files.py'} if have else {'User-Agent': 'get-files.py'})
    with urllib.request.urlopen(request, timeout=60) as answer:
        if have and answer.status != 206:
            have = 0
        total = have + int(answer.headers.get('Content-Length') or 0)
        with open(part, 'ab' if have else 'wb') as out:
            for piece in iter(lambda: answer.read(1 << 20), b''):
                out.write(piece)
                have += len(piece)
                if total > 50 << 20:
                    print('\r  %5.1f of %.1f GB' % (have / 1e9, total / 1e9), end='', flush=True)
    if total > 50 << 20:
        print()
    os.replace(part, to)


def main():
    args = sys.argv[1:]
    ipsw = args.pop(args.index('--ipsw') + 1) if '--ipsw' in args else None
    folders = [a for a in args if not a.startswith('-')]
    if len(folders) != 1:
        sys.exit(__doc__)
    root, check = folders[0], '--check' in args
    fw, apple, bad = os.path.join(root, 'fw'), os.path.join(root, 'apple'), []
    os.makedirs(fw, exist_ok=True)
    os.makedirs(apple, exist_ok=True)

    def one(what, path, url, want):
        if not os.path.exists(path):
            if check:
                print('MISSING ', what)
                bad.append(what)
                return False
            print('getting ', what)
            fetch(url, path)
        ok = sha(path) == want
        print('OK      ' if ok else 'WRONG   ', what, '' if ok else '(checksum differs: delete it and try again)')
        if not ok:
            bad.append(what)
        return ok

    print('--- Wi-Fi and Bluetooth firmware, from linux-firmware')
    for path, want in PUBLIC:
        one(os.path.basename(path), os.path.join(fw, os.path.basename(path)), LINUX + path, want)

    print('--- iPadOS 15.8.8, from Apple (5.05 GB)')
    image = ipsw or os.path.join(apple, IPSW)
    if one(IPSW, image, APPLE, IPSW_SHA) and not check:
        with zipfile.ZipFile(image) as z:
            manifest = plistlib.loads(z.read('BuildManifest.plist'))
            for identity in manifest['BuildIdentities']:
                if identity['Info']['DeviceClass'].lower() == BOARD and identity['Info']['RestoreBehavior'] == 'Erase':
                    break
            else:
                sys.exit('no %s in this restore image' % BOARD)
            files = identity['Manifest']
            system, tree = files['OS']['Info']['Path'], files['DeviceTree']['Info']['Path']
            print('         system image %s, device tree %s' % (system, tree))
            with z.open(tree) as f, open(os.path.join(apple, 'DeviceTree.j81ap.im4p'), 'wb') as out:
                shutil.copyfileobj(f, out)
            rootfs = os.path.join(apple, 'rootfs.apfs')
            if '--no-unpack' not in args and not (os.path.exists(rootfs) and os.path.getsize(rootfs) == ROOTFS_SIZE):
                seven = next((s for s in ('7zz', '7z', '7za') if shutil.which(s)), None)
                if seven is None:
                    sys.exit('7-Zip is needed to unpack the system image: https://www.7-zip.org')
                dmg = os.path.join(apple, os.path.basename(system))
                print('unpacking the system image: 4.8 GB, then 7.1 GB')
                with z.open(system) as f, open(dmg, 'wb') as out:
                    shutil.copyfileobj(f, out, 1 << 22)
                with open(rootfs, 'wb') as out:
                    done = subprocess.run([seven, 'x', '-tdmg', '-so', dmg, '*.apfs'], stdout=out, stderr=subprocess.DEVNULL)
                os.remove(dmg)
                if done.returncode != 0 or os.path.getsize(rootfs) != ROOTFS_SIZE:
                    os.remove(rootfs)
                    sys.exit('the system image did not unpack: try a newer 7-Zip')
            if os.path.exists(rootfs):
                right = sha(rootfs) == ROOTFS_SHA
                print('OK       rootfs.apfs' if right else 'WRONG    rootfs.apfs: delete it and try again')
                if not right:
                    bad.append('rootfs.apfs')

    print('--- from your own tablet (docs/FILES.md, "Samsung and Qualcomm files")')
    for name, ours in TABLET:
        path = os.path.join(fw, name)
        if not os.path.exists(path):
            print('MISSING ', name)
            bad.append(name)
        else:
            print('there   ', name, '' if ours is None else '(as ours)' if sha(path) == ours else '(another version than ours: may still work)')
    print('\n%s' % ('all there' if not bad else 'still to do: %d files' % len(bad)))


if __name__ == '__main__':
    main()
