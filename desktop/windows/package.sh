#!/bin/bash
# Builds tidedropd for Windows and packs it, with everything it needs to run, into
# TideDrop-windows-x64-<version>.zip and the installer TideDrop-Setup-<version>.exe. Run it in an
# MSYS2 UCRT64 shell (see README.md for the packages). The version is TIDEDROP_VERSION from the
# environment (GitHub Actions sets it from the release tag), or else the default in CMakeLists.txt:
#
#   bash desktop/windows/package.sh [build-folder]
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
out=$(realpath -m "${1:-$root/build-windows}")
deps=$out/deps
app=$out/TideDrop
mkdir -p "$out"
version=${TIDEDROP_VERSION:-$(sed -nE 's/^set\(TIDEDROP_VERSION "([^"]+)".*/\1/p' "$root/CMakeLists.txt")}
echo "Building TideDrop $version"

# libqrencode (the Add Device QR code) has no MSYS2 UCRT64 package: build it from its release.
# Static, so there is no DLL to ship: its CMake installs a DLL into lib/, not bin/, where nothing
# finds it at run time (and the DLL search below didn't either, so tidedropd.exe wouldn't start).
if [[ ! -f $deps/lib/libqrencode.a || -e $deps/lib/libqrencode.dll.a ]]; then
    rm -rf "$out/libqrencode" "$deps"
    git clone --quiet --depth 1 --branch v4.1.1 https://github.com/fukuchi/libqrencode.git "$out/libqrencode"
    cmake -S "$out/libqrencode" -B "$out/libqrencode/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$deps" -DBUILD_SHARED_LIBS=OFF -DWITH_TOOLS=NO -DWITHOUT_PNG=ON \
        -DCMAKE_DISABLE_FIND_PACKAGE_Threads=ON \
        -DCMAKE_POLICY_VERSION_MINIMUM=3.5
    cmake --build "$out/libqrencode/build"
    cmake --install "$out/libqrencode/build"
fi
export PKG_CONFIG_PATH=$deps/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}
export PATH=$deps/bin:$PATH

cmake -S "$root" -B "$out/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON -DCMAKE_INSTALL_BINDIR=. \
    -DTIDEDROP_VERSION="$version"
cmake --build "$out/build"
ctest --test-dir "$out/build" --output-on-failure

rm -rf "$app"
cmake --install "$out/build" --prefix "$app" --strip
windeployqt6 --release --no-translations --no-system-d3d-compiler --no-opengl-sw --no-compiler-runtime "$app/tidedropd.exe"

# The MinGW runtime, libsodium and what Qt itself needs (ICU, zstd…): every DLL from MSYS2 or
# $deps that the program or a deployed DLL loads, until nothing new turns up.
while true; do
    missing=$(find "$app" -name '*.exe' -o -name '*.dll' | xargs -d '\n' ldd 2>/dev/null \
        | awk -v deps="$deps" '$3 ~ "^(" ENVIRON["MINGW_PREFIX"] "|" deps ")/" {print $3}' | sort -u \
        | while read -r dll; do [[ -e $app/$(basename "$dll") ]] || echo "$dll"; done)
    [[ -z $missing ]] && break
    cp $missing "$app/"
done

cp "$root/README.md" "$app/README.md"
rm -f "$out"/TideDrop-windows-x64-*.zip "$out"/TideDrop-Setup-*.exe
(cd "$out" && zip -qr "TideDrop-windows-x64-$version.zip" TideDrop)
echo "Built $out/TideDrop-windows-x64-$version.zip"

makensis -V2 -DVERSION="$version" -DSRCDIR="$(cygpath -w "$app")" \
    -DOUTFILE="$(cygpath -w "$out/TideDrop-Setup-$version.exe")" "$(cygpath -w "$root/desktop/windows/installer.nsi")"
echo "Built $out/TideDrop-Setup-$version.exe"
