#!/bin/sh
set -eu
out=$(realpath -m "${1:?usage: build.sh output-directory}")
upx=${2:-$(command -v upx || command -v upx-ucl || true)}
[ -x "$upx" ] || { echo "需要主机构建工具 UPX" >&2; exit 1; }
src=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
cache=${XDG_CACHE_HOME:-$HOME/.cache}/epass-cast/windows
mkdir -p "$out" "$cache"
exec 9>"$cache/build.lock"
flock 9
cd "$cache"
unset CFLAGS CXXFLAGS CPPFLAGS LDFLAGS CC CXX LD AR AS RC STRIP RANLIB CMAKE_TOOLCHAIN_FILE
export PATH=/usr/local/bin:/usr/bin:/bin
fetch() {
    if [ ! -f "$1" ]; then
        curl -fLsS --retry 3 "$2" -o "$1.part"
        mv "$1.part" "$1"
    fi
    echo "$3  $1" | sha256sum -c -
}
archive=x265_4.2.orig.tar.gz
yuv=libyuv-0.0.1904.20250204
yuv_archive=libyuv_0.0.1904.20250204.orig.tar.xz
fetch "$yuv_archive" "https://deb.debian.org/debian/pool/main/liby/libyuv/$yuv_archive" \
    958aeeefcae957a7503202fd7f210678b81f68286e7cc915c8b97feaf1e2d3ab
if [ ! -f "$yuv-build/libyuv.a" ]; then
    tar xf "$yuv_archive"
    cmake -S "$yuv" -B "$yuv-build" -G Ninja -DCMAKE_SYSTEM_NAME=Windows \
        -DCMAKE_SYSTEM_PROCESSOR=AMD64 -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc \
        -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++ -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_DISABLE_FIND_PACKAGE_JPEG=TRUE
    cmake --build "$yuv-build" --target yuv -j4
fi
fetch "$archive" "https://deb.debian.org/debian/pool/main/x/x265/$archive" \
    40b1ea0453e0309f0eba934e0ddf533f8f6295966679e8894e8f1c1c8d5e1210
fetch usbmmidd_v2.zip https://www.amyuni.com/downloads/usbmmidd_v2.zip \
    629b51e9944762bae73948171c65d09a79595cf4c771a82ebc003fbba5b24f51
if [ ! -f build-4.2/libx265.a ]; then
    tar xf "$archive"
    cmake -S x265_4.2/source -B build-4.2 -G Ninja -DCMAKE_SYSTEM_NAME=Windows \
        -DCMAKE_SYSTEM_PROCESSOR=AMD64 -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc \
        -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++ -DCMAKE_RC_COMPILER=x86_64-w64-mingw32-windres \
        -DCMAKE_BUILD_TYPE=Release -DENABLE_SHARED=OFF -DENABLE_CLI=OFF -DENABLE_LIBNUMA=OFF
    cmake --build build-4.2 --target x265-static -j4
fi
mkdir -p driver-resources
(
    cd driver-resources
    while IFS= read -r file; do
        unzip -qo ../usbmmidd_v2.zip "$file"
        type=$(printf '%s' "${file##*.}" | tr '[:lower:]' '[:upper:]')
        printf 'EPASS_%s RCDATA "%s"\n' "$type" "$file"
    done < "$src/driver-files.txt" > driver.rc
    x86_64-w64-mingw32-windres driver.rc -O coff -o driver.o
)
x86_64-w64-mingw32-g++ -std=c++17 -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections -Wall -Wextra -Werror -municode -mwindows \
    -DUNICODE -D_UNICODE -static -s -Ix265_4.2/source -Ibuild-4.2 -I"$yuv/include" \
    "$src/main.cpp" "$src/stream.cpp" "$src/capture.cpp" "$src/usb.cpp" "$src/install.cpp" "$src/virtual.cpp" \
    "$src/graphics_capture.cpp" "$src/tray.cpp" driver-resources/driver.o build-4.2/libx265.a "$yuv-build/libyuv.a" \
    -lwinusb -lsetupapi -lnewdev -lcfgmgr32 -lgdi32 -lshell32 -lole32 -lwinmm -lavrt -ld3d11 -ldxgi -o unpacked.exe
"$upx" --best --lzma --compress-resources=0 unpacked.exe
cp unpacked.exe "$out/epass-cast.exe.tmp"
# MSVC /SWAPRUN:CD 的 PE 标志让拔线后的清理代码仍可从本机分页。
python3 - "$out/epass-cast.exe.tmp" <<'PY'
import struct
import sys

with open(sys.argv[1], "r+b") as exe:
    exe.seek(0x3c)
    pe, = struct.unpack("<I", exe.read(4))
    exe.seek(pe)
    assert exe.read(4) == b"PE\0\0"
    exe.seek(pe + 22)
    flags, = struct.unpack("<H", exe.read(2))
    exe.seek(pe + 22)
    exe.write(struct.pack("<H", flags | 0x0400))
PY
mv "$out/epass-cast.exe.tmp" "$out/epass-cast.exe"
tar -czf "$out/windows-source.tar.gz" "$archive" "$yuv_archive" -C "$src/.." \
    windows/build.sh windows/driver-files.txt windows/cast.h windows/tray.cpp windows/main.cpp \
    windows/usb.cpp windows/stream.cpp windows/capture.cpp windows/capture.h windows/graphics_capture.cpp \
    windows/graphics_capture.h windows/install.cpp windows/virtual.cpp
