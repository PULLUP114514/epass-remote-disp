#!/bin/sh
set -eu
output=$(realpath -m "${1:?usage: build.sh /path/to/epass-cast}")
src=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
cache=${XDG_CACHE_HOME:-$HOME/.cache}/epass-cast/$(uname -m)
mkdir -p "$cache" "$(dirname "$output")"
exec 9>"$cache/build.lock"
flock 9
cd "$cache"
unset CFLAGS CXXFLAGS LDFLAGS CPPFLAGS CROSS_COMPILE CONFIGURE_FLAGS CONFIG_SITE PKG_CONFIG_SYSROOT_DIR PKG_CONFIG_PATH LD AR AS NM RANLIB STRIP
export PATH=/usr/local/bin:/usr/bin:/bin CC=musl-gcc PKG_CONFIG_LIBDIR=/nonexistent
prefix=$cache/prefix
fetch() {
    if [ ! -f "$1" ]; then curl -fLsS --retry 3 "$2" -o "$1.part"; mv "$1.part" "$1"; fi
    echo "$3  $1" | sha256sum -c -
}
if [ ! -e "$prefix/lib/libdbus-1.a" ]; then
    fetch dbus-1.16.2.tar.xz https://dbus.freedesktop.org/releases/dbus/dbus-1.16.2.tar.xz 0ba2a1a4b16afe7bceb2c07e9ce99a8c2c3508e5dec290dbb643384bd6beb7e2
    tar xf dbus-1.16.2.tar.xz
    meson setup dbus-build dbus-1.16.2 --prefix="$prefix" --libdir=lib --buildtype=release \
        -Ddefault_library=static -Dauto_features=disabled -Dmessage_bus=false -Dtools=false
    meson compile -C dbus-build
    meson install -C dbus-build
fi
if [ ! -e "$prefix/lib/libusb-1.0.a" ]; then
    fetch libusb-1.0.30.tar.bz2 https://github.com/libusb/libusb/releases/download/v1.0.30/libusb-1.0.30.tar.bz2 fea36f34f9156400209595e300840767ab1a385ede1dc7ee893015aea9c6dbaf
    tar xf libusb-1.0.30.tar.bz2
    mkdir -p uapi
    ln -sfn /usr/include/linux uapi/linux
    ln -sfn /usr/include/asm-generic uapi/asm-generic
    asm=/usr/include/asm
    [ -d "$asm" ] || asm=/usr/include/$(gcc -print-multiarch)/asm
    ln -sfn "$asm" uapi/asm
    (cd libusb-1.0.30 && CPPFLAGS="-I$cache/uapi" ./configure --prefix="$prefix" --disable-udev --disable-shared && make -j4 && make install)
fi
export PKG_CONFIG_LIBDIR="$prefix/lib/pkgconfig"
xxd -i -n kde_script "$src/kde-mode.sh" >kde-script.h
musl-gcc -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra -Werror -static -s -I"$cache" "$src/main.c" "$src/portal.c" \
    $(pkg-config --static --cflags --libs dbus-1 libusb-1.0) -o "$output.tmp"
mv "$output.tmp" "$output"
