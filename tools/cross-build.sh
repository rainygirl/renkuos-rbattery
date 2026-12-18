#!/bin/sh
# Cross-compile rbattery on a workstation with Docker, producing
# dist/<arch>/rbattery with its resources (signature, flags, version)
# attached. Uses the RenkuOS build trees in local containers, as R Tailscale's
# gui/tray/cross-build.sh does:
#
#   tools/cross-build.sh x86_gcc2   gcc 2.95, the primary compiler of the
#                                   32-bit hybrid (vaio-p-builder): Deskbar
#                                   there is a gcc2 program and loads only
#                                   gcc2 add-ons
#   tools/cross-build.sh x86_64     gcc 13, an x86_64 sysroot (haiku-chromium)
#   tools/cross-build.sh arm64      gcc 13, the arm64 tree (haiku-builder)
#
#   ARM64_CONTAINER   default haiku-builder
#   ARM64_GENERATED   default /root/renku-arm64-work/generated.arm64
#   X64_CONTAINER     default haiku-chromium
#   X64_SYSROOT       default /root/sysroot-x64
#   X64_CXX           default /root/gen-x64/cross-tools-x86_64/bin/x86_64-unknown-haiku-g++
#   X86_CONTAINER     default vaio-p-builder
#   X86_GENERATED     default /vaio-p/work/generated.x86_gcc2h
#   X86_SOURCE        default /vaio-p/work/renku (Haiku source tree, for gcc2's headers)
set -e

ARCH="$1"
HERE="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$HERE/dist/$ARCH"

ARM64_CONTAINER="${ARM64_CONTAINER:-haiku-builder}"
ARM64_GENERATED="${ARM64_GENERATED:-/root/renku-arm64-work/generated.arm64}"
X64_CONTAINER="${X64_CONTAINER:-haiku-chromium}"
X64_SYSROOT="${X64_SYSROOT:-/root/sysroot-x64}"
X64_CXX="${X64_CXX:-/root/gen-x64/cross-tools-x86_64/bin/x86_64-unknown-haiku-g++}"
X86_CONTAINER="${X86_CONTAINER:-vaio-p-builder}"
X86_GENERATED="${X86_GENERATED:-/vaio-p/work/generated.x86_gcc2h}"
X86_SOURCE="${X86_SOURCE:-/vaio-p/work/renku}"

CXXFLAGS="-O2 -Wall -Wno-multichar"

require_container() {
	docker exec "$1" true 2>/dev/null \
		|| { echo "container '$1' is not running" >&2; exit 1; }
}

source_tar() {
	( cd "$HERE" && COPYFILE_DISABLE=1 tar --no-xattrs -cf - \
		rbattery.cpp battery_logic.h health_history.h rbattery_strings.h )
}

case "$ARCH" in
arm64|x86_64|x86_gcc2) ;;
*)
	echo "usage: $0 x86_gcc2|x86_64|arm64" >&2
	exit 1
	;;
esac

mkdir -p "$OUT"
rm -f "$OUT/rbattery"

case "$ARCH" in
arm64)
	require_container "$ARM64_CONTAINER"
	G="$ARM64_GENERATED"
	P="$G/objects/haiku/arm64/packaging/packages_build/minimum"
	source_tar | docker exec -i "$ARM64_CONTAINER" sh -c "
		set -e
		W=/tmp/rbattery-cross-\$\$
		mkdir -p \$W/sysroot/boot/system && cd \$W && tar xf -
		ln -sfn $P/hpkg_-haiku_devel.hpkg/contents/develop \$W/sysroot/boot/system/develop
		SYSLIBS=\$(ls -d $G/build_packages/gcc_syslibs-*-arm64/lib | head -1)
		$G/cross-tools-arm64/bin/aarch64-unknown-haiku-g++ --sysroot=\$W/sysroot \
			$CXXFLAGS -o rbattery rbattery.cpp -Xlinker -soname=_APP_ \
			-L$P/hpkg_-haiku.hpkg/contents/lib -L\$SYSLIBS -lbe -lstdc++ >&2
		tar cf - rbattery; cd /; rm -rf \$W" \
		| tar xf - -C "$OUT"
	;;
x86_64)
	require_container "$X64_CONTAINER"
	source_tar | docker exec -i "$X64_CONTAINER" sh -c "
		set -e
		W=/tmp/rbattery-cross-\$\$; mkdir -p \$W && cd \$W && tar xf -
		$X64_CXX --sysroot=$X64_SYSROOT $CXXFLAGS -o rbattery rbattery.cpp \
			-Xlinker -soname=_APP_ \
			-L$X64_SYSROOT/boot/system/develop/lib -L$X64_SYSROOT/boot/system/lib \
			-lbe -lstdc++ >&2
		tar cf - rbattery; cd /; rm -rf \$W" \
		| tar xf - -C "$OUT"
	;;
x86_gcc2)
	# Flags as jam uses them for the hybrid's own gcc2 programs.
	require_container "$X86_CONTAINER"
	G="$X86_GENERATED"
	H="$X86_SOURCE"
	source_tar | docker exec -i "$X86_CONTAINER" sh -c "
		set -e
		W=/tmp/rbattery-cross-\$\$; mkdir -p \$W && cd \$W && tar xf -
		CROSS=$G/cross-tools-x86_gcc2
		GCCLIB=\$(ls -d \$CROSS/lib/gcc-lib/i586-pc-haiku/2.95.3-*)
		O=$G/objects/haiku/x86_gcc2/release
		SYSLIBS=\$(ls -d $G/build_packages/gcc_syslibs_devel-*/develop/lib | head -1)
		INC=\"-I$H/headers/cpp -I$H/headers/glibc -I$H/headers/posix
			-I$H/headers/build/gcc-2.95.3 -I$H/headers -I$H/headers/os
			-I$H/headers/config\"
		for d in app device drivers interface kernel locale storage support; do
			INC=\"\$INC -I$H/headers/os/\$d\"
		done
		\$CROSS/bin/i586-pc-haiku-g++ -c rbattery.cpp $CXXFLAGS \
			-march=pentium -nostdinc -DARCH_x86 \$INC -o rbattery.o >&2
		\$CROSS/bin/i586-pc-haiku-g++ -nostdlib -Xlinker --no-undefined \
			-Xlinker -soname=_APP_ -o rbattery \
			\$O/system/glue/arch/x86/crti.o \$GCCLIB/crtbegin.o \
			\$O/system/glue/start_dyn.o \$O/system/glue/init_term_dyn.o \
			rbattery.o \$O/kits/libbe.so \$O/system/libroot/libroot.so \
			$G/objects/haiku/x86_gcc2/packaging/packages_build/regular/hpkg_-haiku.hpkg/contents/lib/libstdc++.r4.so \
			\$SYSLIBS/libgcc.a \$GCCLIB/crtend.o \$O/system/glue/arch/x86/crtn.o >&2
		tar cf - rbattery; cd /; rm -rf \$W" \
		| tar xf - -C "$OUT"
	;;
esac

# Signature, flags and version, with the arm64 tree's host rc/xres (they
# work on any Haiku ELF).
require_container "$ARM64_CONTAINER"
( cd "$HERE" && COPYFILE_DISABLE=1 tar --no-xattrs -cf - rbattery.rdef -C "$OUT" rbattery ) \
	| docker exec -i "$ARM64_CONTAINER" sh -c "
		set -e
		W=/tmp/rbattery-res-\$\$; mkdir -p \$W && cd \$W && tar xf -
		T=$ARM64_GENERATED/objects/linux/arm64/release/tools
		RC=\$T/rc/rc; [ -x \$RC ] || RC=\$T/rc
		export LD_LIBRARY_PATH=$ARM64_GENERATED/objects/linux/lib
		\$RC -o rbattery.rsrc rbattery.rdef >&2
		\$T/xres -o rbattery rbattery.rsrc >&2
		tar cf - rbattery; cd /; rm -rf \$W" \
	| tar xf - -C "$OUT"
chmod +x "$OUT/rbattery"
file "$OUT/rbattery"
