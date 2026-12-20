#!/bin/bash
# The Galaxy Tab S2's Wi-Fi driver for our kernel: Linux's ath10k (SDIO, QCA6174) on the same layer as ath11k (build.sh, which
# is run first: the sources' archives and FreeBSD's patched tree are its own). What comes out: $XNUDEPS/build/ath10k/out/ath10k.o
set -e
ROOT=$(cd "$(dirname "$(readlink -f "$0")")/../.." && pwd)
source "$ROOT/kernel/env.sh"
W=$ROOT/kernel/lx
B=$XNUDEPS/build/ath10k
V=7.0.14
A=linux-$V/drivers/net/wireless/ath
mkdir -p "$B/src"; cd "$B"
[ -f src/ath10k/core.c ] || tar xJf ../ath11k/linux-$V.tar.xz -C src --strip-components=5 $A/ath10k $A/ath.h $A/regd.c $A/regd.h $A/regd_common.h $A/hw.c $A/reg.h $A/key.c $A/main.c $A/dfs_pattern_detector.h $A/dfs_pri_detector.h $A/spectral_common.h
# (a field this layer's ieee80211_hw does not have)
sed -i "/hw->max_mtu = ETH_DATA_LEN/d" src/ath10k/sdio.c
S=$XNUDEPS/build/ath11k/freebsd/sys
ln -sfn ../ath11k/gen gen

# --- compile: the driver's files that are built so far, and ours
DRIVER="sdio mac debug core htc htt htt_rx htt_tx txrx wmi wmi-tlv bmi hw p2p swap"
OURS="lx_base lx_80211 lx_wpa lx_sdio lx10_bus"
export IPHONEOS_DEPLOYMENT_TARGET=16.5
CC="clang -target arm64-apple-darwin"
LD=$XNUDEPS/host/bin/ld64
CFLAGS="-mkernel -mgeneral-regs-only -fno-builtin -fno-common -ffreestanding -fno-strict-aliasing
	-funsigned-char -nostdinc -std=gnu17 -O2 -g -w
	-D__FreeBSD__=15 -D_KERNEL -DKLD_MODULE -DHAVE_KERNEL_OPTION_HEADERS -include opt_global.h
	-I$W/include -Igen -I$S -I$S/contrib/ck/include
	-I$S/compat/linuxkpi/common/include -I$S/compat/linuxkpi/dummy/include
	-include $S/compat/linuxkpi/common/include/linux/kconfig.h -DLINUXKPI_VERSION=70000"
DFLAGS="-Isrc/ath10k -Isrc -include $W/include/lx_prelude.h -include $W/include/lx10.h -DCONFIG_ATH10K_SDIO -DACPI_DISABLED -DLX_ATH10K
	-DKBUILD_MODNAME=\"ath10k\""
# two headers are the kernel's: what it offers this object (kernel/lx/include/lx_os.h), and its QMI
# helpers (kernel/lx/include/linux/soc/qcom/qmi.h)
for h in lx qmi; do
	[ -f "$XNU_SRC/bsd/sys/board/$h.h" ] || { echo "lx/build.sh: the kernel tree has no bsd/sys/board/$h.h (kernel/build.sh first)" >&2; exit 1; }
done
DFLAGS="$DFLAGS -DLX_HAKIOS_LX_H=\"$XNU_SRC/bsd/sys/board/lx.h\" -DLX_HAKIOS_QMI_H=\"$XNU_SRC/bsd/sys/board/qmi.h\""
mkdir -p obj out
rm -f obj/*.err
compile() {		# compile SOURCE OBJECT [FLAGS]: only when the object is older than anything it was made of
	local src=$1 obj=$2
	shift 2
	if [ -f "$obj" ] && [ -f "$obj.d" ] && [ -z "$(find $(sed -e 's/^[^:]*://' -e 's/\\$//' "$obj.d") "$0" -newer "$obj" 2>/dev/null | head -1)" ]; then
		return
	fi
	$CC $CFLAGS "$@" -MMD -MF "$obj.d" -c "$src" -o "$obj" 2> "$obj.err" || rm -f "$obj"
}
compile src/regd.c obj/ath_regd.o $DFLAGS &
for f in $DRIVER; do compile src/ath10k/$f.c obj/ath10k_$f.o $DFLAGS & done
for f in $(for o in $OURS; do echo "$W"/src/$o.c; done); do [ -f "$f" ] && compile "$f" obj/lx_$(basename "$f" .c).o $DFLAGS -I$W/src & done
wait
bad=
for f in obj/*.err; do
	[ -s "$f" ] && [ ! -f "${f%.err}" ] && { echo "--- $(basename "$f" .o.err)"; grep -m6 -A3 "error:" "$f"; bad=1; }
done
[ -z "$bad" ] || exit 1
OBJECTS=$(echo obj/ath_regd.o; for f in $DRIVER; do echo obj/ath10k_$f.o; done; for f in $(for o in $OURS; do echo "$W"/src/$o.c; done); do echo obj/lx_$(basename "$f" .c).o; done)

# --- tie it all into one object. What it then still wants is one of three things: a call of the
# kernel's (board/lx.h; the QMI helpers; the handful of C library functions XNU has under the same
# names with the same meaning), a function of a part of the driver that is not built yet, or a
# mistake. The second kind gets a stub each that says its name and answers 0; anything else
# missing ends the build.
KERNEL="memcmp memcpy memmove memset strcmp strncmp strlen strchr strrchr strlcpy strlcat bzero
	snprintf vsnprintf __stack_chk_fail __stack_chk_guard"
# (the linker this is built with on Linux, lld, makes no object of many: the names are counted here, and what is ours is
# renamed at the end so that it meets none of the kernel's)
llvm-nm -U -g --format=just-symbols $OBJECTS | grep '^_' | sort > out/defined.txt
uniq -d out/defined.txt | grep . && { echo "lx/build10.sh: defined twice" >&2; exit 1; }
llvm-nm -u --format=just-symbols $OBJECTS | grep '^_' | sort -u | comm -23 - out/defined.txt | sed 's/^_//' > out/undefined.txt
: > out/stubs.txt
: > out/stubs.s
missing=
for s in $(cat out/undefined.txt); do
	case " $(echo $KERNEL) " in *" $s "*) continue ;; esac
	case $s in
	lx_os_*|qmi_*|hakios_qmi_*|section\$*) continue ;;
	ath10k_*|__ath10k_*) ;;
	*) echo "lx/build.sh: nothing defines $s" >&2; missing=1; continue ;;
	esac
	echo $s >> out/stubs.txt
	printf '\t.globl _%s\n_%s:\n\tadrp x0, 1f@PAGE\n\tadd x0, x0, 1f@PAGEOFF\n\tb _lx_stub\n\t.cstring\n1:\t.asciz "%s"\n\t.text\n\t.p2align 2\n' \
		$s $s $s >> out/stubs.s
done
[ -z "$missing" ] || exit 1
$CC -c out/stubs.s -o out/stubs.o
rm -rf out/o; mkdir out/o
{ cat out/defined.txt; llvm-nm -U -g --format=just-symbols out/stubs.o | grep '^_' || true; } |
	grep -vxE '_lx_(prepare|start|stop|transmit)' | sed 's/^_\(.*\)/_\1 _wlan_\1/' > out/rename.txt
for o in $OBJECTS out/stubs.o; do llvm-objcopy --redefine-syms=out/rename.txt $o out/o/$(basename $o); done
rm -f out/ath10k.a; llvm-ar rcs --format=darwin out/ath10k.a out/o/*.o
echo "lx/build10.sh: out/ath10k.a; $(wc -l < out/stubs.txt) stubs: $(tr '\n' ' ' < out/stubs.txt)"
