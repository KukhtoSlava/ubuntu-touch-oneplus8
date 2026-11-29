#!/bin/bash
# Build boot.img + device tarball for instantnoodle.
# Usage: ./build.sh [-b workdir] [-k]   (args are passed to build/build.sh)
set -xe

HERE="$(cd "$(dirname "$0")" && pwd)"
cd "$HERE"

[ -d build ] || git clone https://gitlab.com/ubports/porting/community-ports/halium-generic-adaptation-build-tools build

# Use the local kernel checkout instead of cloning it again.
KERNEL_LOCAL="${KERNEL_LOCAL:-$HERE/../kernel}"
mkdir -p workdir/downloads
[ -e workdir/downloads/android_kernel_oneplus_sm8250 ] || \
    ln -s "$(realpath "$KERNEL_LOCAL")" workdir/downloads/android_kernel_oneplus_sm8250

# DEBUG=1: also ship overlay-debug (SSH with the porting key, USB networking
# instead of MTP). The build tools only read overlay/, so merge it in for the
# build and take it out again afterwards. Never for published images.
if [ "${DEBUG:-0}" = 1 ]; then
    DEBUG_LIST="$HERE/workdir/overlay-debug.files"
    (cd overlay-debug && find . ! -type d) > "$DEBUG_LIST"
    cp -a overlay-debug/. overlay/
    trap 'cd "$HERE" && sed "s|^\./|overlay/|" "$DEBUG_LIST" | xargs -r -d "\n" rm -f && find overlay -type d -empty -delete' EXIT
fi

# The overlay is copied into the rootfs with these modes: drop group/other
# write bits a umask of 002 leaves behind (sshd StrictModes, /etc, /usr).
chmod -R go-w overlay
chmod -R a+rX overlay

# Lineage builds this kernel with TARGET_KERNEL_ADDITIONAL_FLAGS.
export BRAND_SHOW_FLAG=oneplus

./build/build.sh -b workdir "$@"
