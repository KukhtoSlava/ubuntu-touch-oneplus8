#!/bin/sh
# lomiri-push-service with TCP keep-alive every 15 minutes instead of Go's
# default 15 seconds (keepalive-15min.patch). The keep-alive replies from
# push.ubports.com woke the sleeping phone ~240 times an hour through Wi-Fi
# wake-on-LAN (PLAN.md, D25). Its occasional HTTP requests (connectivity
# check, host list) keep no idle connection for the same reason.
#
# Same source as the image's package (lomiri-push-service
# 0.100.1+0~20261126144206.4+ubports24.04.2~1.gbpee1b20: commit ee1b200,
# branch ubports/24.04-2.x) and the same Go (1.22.2, noble's), cross-built
# with the port's clang and sysroot. go-sqlite3 uses its bundled SQLite
# (the package links the system one; same schema, no ABI concern).
# Installs into the overlay: /usr/lib/lomiri-push-service/lomiri-push-service.
#
# When UBports ships the fix (or a newer push service), drop this.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
T=$HERE/..
SR=$T/sysroot
OV=${1:-$T/oneplus-instantnoodle/overlay/system}
CLANG=$T/oneplus-instantnoodle/workdir/downloads/linux-x86/clang-r450784e/bin/clang
STRIP=$T/oneplus-instantnoodle/workdir/downloads/linux-x86/clang-r450784e/bin/llvm-strip
GO=$T/tools/go-dl/go/bin/go
COMMIT=ee1b200
SRC=$HERE/src
if [ ! -x "$GO" ]; then
    echo "Go 1.22.2 missing: tools/go-dl/go (https://go.dev/dl/go1.22.2.linux-amd64.tar.gz," >&2
    echo "sha256 5901c52b7a78002aeff14a21f93e0f064f74ce1360fce51c6ee68cd471216a17)" >&2
    exit 1
fi
if [ ! -d "$SRC" ]; then
    git clone -q https://gitlab.com/ubports/development/core/lomiri-push-service.git "$SRC"
fi
cd "$SRC"
git checkout -q -f "$COMMIT"
git apply "$HERE/keepalive-15min.patch"
export GOPATH=$T/tools/go-dl/gopath GOCACHE=$T/tools/go-dl/cache GOTOOLCHAIN=local
export CGO_ENABLED=1 GOOS=linux GOARCH=arm64 GODEBUG=cgocheck=0
export CC="$CLANG --target=aarch64-linux-gnu --sysroot=$SR"
export CGO_LDFLAGS="-fuse-ld=lld -Wl,--allow-shlib-undefined -Wl,-rpath-link,$SR/usr/lib/aarch64-linux-gnu -Wl,-rpath-link,$SR/lib/aarch64-linux-gnu"
export PKG_CONFIG_SYSROOT_DIR=$SR
export PKG_CONFIG_LIBDIR=$SR/usr/lib/aarch64-linux-gnu/pkgconfig:$SR/usr/share/pkgconfig
"$GO" build -trimpath -o "$HERE/lomiri-push-service" ./cmd/lomiri-push-service
git checkout -q -f "$COMMIT" # leave the tree clean
install -d "$OV/usr/lib/lomiri-push-service"
"$STRIP" -o "$OV/usr/lib/lomiri-push-service/lomiri-push-service" "$HERE/lomiri-push-service"
chmod 755 "$OV/usr/lib/lomiri-push-service/lomiri-push-service"
echo "installed into $OV/usr/lib/lomiri-push-service/lomiri-push-service"
