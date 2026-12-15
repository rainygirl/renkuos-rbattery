#!/bin/sh
# make-hpkg.sh - turn dist/<arch>/rbattery into an installable package.
#
#   tools/make-hpkg.sh x86_gcc2     # or x86_64, arm64; default: this machine
#
# Build dist/<arch>/rbattery first, with tools/cross-build.sh <arch> (or
# `make` on Haiku and copy it there). On RenkuOS/Haiku the system's package
# tool is used; anywhere else the Linux build of it in the arm64 RenkuOS build
# tree inside a local Docker container. The package only holds files, so
# either can make the package of any architecture.
#
# The x86_gcc2 package keeps the plain name rbattery (no _x86 suffix): the
# binary is a gcc2 Deskbar add-on built with the hybrid's primary compiler.
#
# Writes dist/rbattery-<version>-<revision>-<arch>.hpkg.
#
#   REVISION   package revision (default 1)
#   PACKAGER   packager field (default "RENKU <renku@localhost>")
#   VENDOR     vendor field (default "RENKU")
#   ARM64_CONTAINER, ARM64_GENERATED   for the Docker route (default
#              haiku-builder, /root/renku-arm64-work/generated.arm64)
set -eu

VERSION=1.1.0
REVISION=${REVISION:-1}
ARM64_CONTAINER=${ARM64_CONTAINER:-haiku-builder}
ARM64_GENERATED=${ARM64_GENERATED:-/root/renku-arm64-work/generated.arm64}

die() { echo "error: $*" >&2; exit 1; }

here=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
if [ "$(uname -s)" = Haiku ]; then
	native=1
else
	native=0
	docker exec "$ARM64_CONTAINER" true 2>/dev/null \
		|| die "not on RenkuOS/Haiku, and container $ARM64_CONTAINER is not running"
fi

if [ $# -ge 1 ]; then
	arch=$1
else
	[ $native = 1 ] || die "pass the architecture: x86_gcc2, x86_64 or arm64"
	arch=$(getarch)
fi
case $arch in
	arm64|x86_64|x86_gcc2) ;;
	*) die "unknown architecture $arch: x86_gcc2, x86_64 or arm64" ;;
esac

name=rbattery
dist=$here/dist/$arch
[ -f "$dist/rbattery" ] || die "missing $dist/rbattery (run tools/cross-build.sh $arch)"

stage=$here/dist/.stage-$arch
rm -rf "$stage"
mkdir -p "$stage/bin" "$stage/documentation/packages/$name"
install -m 0755 "$dist/rbattery" "$stage/bin/rbattery"
cp "$here"/README*.md "$here/LICENSE" "$stage/documentation/packages/$name/"
chmod 0644 "$stage/documentation/packages/$name"/*

cat > "$stage/.PackageInfo" <<INFO
name		$name
version		$VERSION-$REVISION
architecture	$arch
summary		"Deskbar tray battery gauge"
description	"R Battery reads the ACPI battery and shows the charge as a small battery icon in the Deskbar tray. The tooltip gives the percentage, the charging state, a smoothed time to empty or to full, and the battery health (last full charge against the design capacity). Click the icon for the battery details (cycle count, chemistry, model, serial number, as far as the firmware reports them) and to set the low battery notifications (by default at 15% and 7%, once per discharge) and an optional notification when charging has finished. Run rbattery once to add the tray item and rbattery --remove to take it away; rbattery --help lists the command line readings."
packager	"${PACKAGER:-RENKU <renku@localhost>}"
vendor		"${VENDOR:-RENKU}"
copyrights {
	"2026 rainygirl"
}
licenses {
	"MIT"
}
urls {
	"https://github.com/rainygirl/renkuos-rbattery"
}
provides {
	$name = $VERSION
	cmd:rbattery = $VERSION
}
requires {
	haiku
}
INFO

out=$here/dist/$name-$VERSION-$REVISION-$arch.hpkg
rm -f "$out"
if [ $native = 1 ]; then
	(cd "$stage" && package create -q "$out")
	package list "$out"
else
	remote=/tmp/rbattery-hpkg.$$
	docker exec "$ARM64_CONTAINER" mkdir -p "$remote/root"
	COPYFILE_DISABLE=1 tar --no-xattrs --no-mac-metadata -cf - -C "$stage" . \
		| docker exec -i "$ARM64_CONTAINER" tar xf - --no-same-owner -C "$remote/root"
	docker exec "$ARM64_CONTAINER" sh -c "
		export LD_LIBRARY_PATH=$ARM64_GENERATED/objects/linux/lib
		P=$ARM64_GENERATED/objects/linux/arm64/release/tools/package/package
		cd '$remote/root' && \$P create -q ../pkg.hpkg && \$P list ../pkg.hpkg"
	docker cp "$ARM64_CONTAINER:$remote/pkg.hpkg" "$out"
	docker exec "$ARM64_CONTAINER" rm -rf "$remote"
fi
rm -rf "$stage"
echo "$out"
