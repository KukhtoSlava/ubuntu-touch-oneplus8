#!/bin/sh
# Build the patched lomiri-system-compositor for the device overlay.
#
# Patch (0001-virtual-outputs-and-remote-input.patch, on upstream e1a405b =
# package 1.0.0+0~20260819165408.1+ubports24.04.2):
#  - virtual outputs (Mir screencast-created, used by deskstream) are never
#    powered off with the panel and are not reported as the device's
#    ActiveOutputs over D-Bus, but keep sessions visible;
#  - input from devices named "deskstream*" does not wake the panel or
#    extend its timeout.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
TOP=$(cd "$HERE/../.." && pwd)
SRC=$TOP/src/lomiri-system-compositor
CLANG=$TOP/oneplus-instantnoodle/workdir/downloads/linux-x86/clang-r450784e/bin
OUT=$TOP/oneplus-instantnoodle/overlay/system/usr/sbin/lomiri-system-compositor

[ -d "$SRC" ] || git clone https://gitlab.com/ubports/development/core/lomiri-system-compositor.git "$SRC"
cd "$SRC"
if ! git diff --quiet e1a405b -- src/; then
    echo "using the already patched tree in $SRC"
else
    git checkout -q e1a405b
    git apply "$HERE/0001-virtual-outputs-and-remote-input.patch"
fi
mkdir -p build-arm64
cd build-arm64
cmake .. -DCMAKE_TOOLCHAIN_FILE="$TOP/tools/aarch64-ut.cmake" \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo -DMIR_ENABLE_TESTS=OFF >/dev/null
make -j"$(nproc)" lomiri-system-compositor
mkdir -p "$(dirname "$OUT")"
"$CLANG/llvm-strip" -o "$OUT" bin/lomiri-system-compositor
chmod 755 "$OUT"
echo "installed $OUT"
