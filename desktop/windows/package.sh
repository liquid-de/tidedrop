#!/bin/bash
# Builds tidedropd for Windows and packs it, with everything it needs to run, into
# TideDrop-windows-x64.zip and the installer TideDrop-Setup-<version>.exe. Run it in an MSYS2
# UCRT64 shell (see README.md for the packages):
#
#   bash desktop/windows/package.sh [build-folder]
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
out=$(realpath -m "${1:-$root/build-windows}")
deps=$out/deps
app=$out/TideDrop
mkdir -p "$out"

# libqrencode (the Add Device QR code) has no MSYS2 UCRT64 package: build it from its release.
if [[ ! -f $deps/lib/pkgconfig/libqrencode.pc ]]; then
    rm -rf "$out/libqrencode"
    git clone --quiet --depth 1 --branch v4.1.1 https://github.com/fukuchi/libqrencode.git "$out/libqrencode"
    cmake -S "$out/libqrencode" -B "$out/libqrencode/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$deps" -DBUILD_SHARED_LIBS=ON -DWITH_TOOLS=NO -DWITHOUT_PNG=ON \
        -DCMAKE_POLICY_VERSION_MINIMUM=3.5
    cmake --build "$out/libqrencode/build"
    cmake --install "$out/libqrencode/build"
fi
export PKG_CONFIG_PATH=$deps/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}
export PATH=$deps/bin:$PATH

cmake -S "$root" -B "$out/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON -DCMAKE_INSTALL_BINDIR=.
cmake --build "$out/build"
ctest --test-dir "$out/build" --output-on-failure

rm -rf "$app"
cmake --install "$out/build" --prefix "$app" --strip
windeployqt6 --release --no-translations --no-system-d3d-compiler --no-opengl-sw --no-compiler-runtime "$app/tidedropd.exe"

# The MinGW runtime, libsodium, libqrencode and what Qt itself needs (ICU, zstd…): every DLL
# from MSYS2 or $deps that the program or a deployed DLL loads, until nothing new turns up.
while true; do
    missing=$(find "$app" -name '*.exe' -o -name '*.dll' | xargs -d '\n' ldd 2>/dev/null \
        | awk -v deps="$deps" '$3 ~ "^(" ENVIRON["MINGW_PREFIX"] "|" deps ")/" {print $3}' | sort -u \
        | while read -r dll; do [[ -e $app/$(basename "$dll") ]] || echo "$dll"; done)
    [[ -z $missing ]] && break
    cp $missing "$app/"
done

cp "$root/README.md" "$app/README.md"
rm -f "$out/TideDrop-windows-x64.zip"
(cd "$out" && zip -qr TideDrop-windows-x64.zip TideDrop)
echo "Built $out/TideDrop-windows-x64.zip"

version=$(sed -nE 's/^project\(tidedrop VERSION ([0-9]+\.[0-9]+\.[0-9]+).*/\1/p' "$root/CMakeLists.txt")
rm -f "$out"/TideDrop-Setup-*.exe
makensis -V2 -DVERSION="$version" -DSRCDIR="$(cygpath -w "$app")" \
    -DOUTFILE="$(cygpath -w "$out/TideDrop-Setup-$version.exe")" "$(cygpath -w "$root/desktop/windows/installer.nsi")"
echo "Built $out/TideDrop-Setup-$version.exe"
