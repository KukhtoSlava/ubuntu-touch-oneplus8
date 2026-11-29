#!/bin/bash
# Full build without root: boot.img + system.img into out/images.
# system-image-from-ota.sh wants sudo for a loop mount; under fakeroot with a
# sudo stand-in it falls back to mke2fs -d. umask 022 keeps directory modes
# from the tarballs (002 would turn /etc and /usr/lib into 0775).
set -e
umask 022
HERE="$(cd "$(dirname "$0")" && pwd)"
cd "$HERE"
TOOLS="${TOOLS:-$HERE/../tools}"
HOSTBIN="${HOSTBIN:-/aosp/lineage/out/host/linux-x86/bin}"   # img2simg

rm -rf ota out/images
# Our userspace into the overlay first: the PC desktop (deskshell), the
# streamer and its phone-side pieces (deskstream).
"$HERE/../deskshell/install.sh" "$HERE/overlay/system"
"$HERE/../deskstream/install.sh" "$HERE/overlay/system"
./build.sh "$@"
./build/prepare-fake-ota.sh out/device_instantnoodle_usrmerge.tar.xz ota
PATH="$TOOLS/fakesudo:$HOSTBIN:$PATH" fakeroot \
    ./build/system-image-from-ota.sh ota/ubuntu_command out/images
ls -la out/images
