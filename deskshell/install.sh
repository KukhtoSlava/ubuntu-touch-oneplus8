#!/bin/sh
# Install deskshell into the device overlay: the compositor, its QML, the
# user service, and Qt 5's Wayland compositor + client plugins (not in the
# Ubuntu Touch image; from noble's qtwayland5 packages in the sysroot).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
OV=${1:-$HERE/../oneplus-instantnoodle/overlay/system}
SR=$HERE/../sysroot
STRIP=$HERE/../oneplus-instantnoodle/workdir/downloads/linux-x86/clang-r450784e/bin/llvm-strip
"$HERE/build.sh"
install -d "$OV/usr/libexec/deskshell" "$OV/usr/share/deskshell/qml" \
    "$OV/usr/lib/systemd/user/ubuntu-touch-session.target.wants"
"$STRIP" -o "$OV/usr/libexec/deskshell/deskshell" "$HERE/deskshell"
chmod 755 "$OV/usr/libexec/deskshell/deskshell"
# Opt-in preload for Qt 6 apps (DESKSHELL_QT6_GLES=1, see deskapi.cpp).
"$STRIP" -o "$OV/usr/lib/aarch64-linux-gnu/libdeskshell-glesonly.so" "$HERE/libdeskshell-glesonly.so"
chmod 644 "$OV/usr/lib/aarch64-linux-gnu/libdeskshell-glesonly.so"
cp -a "$HERE/qml/." "$OV/usr/share/deskshell/qml/"
# Lomiri.Components for deskshell's apps without the phone's vibration.
"$HERE/mkappqml.sh" "$OV/usr/share/deskshell/appqml"
install -m644 "$HERE/data/deskshell.service" "$OV/usr/lib/systemd/user/"
ln -sf ../deskshell.service "$OV/usr/lib/systemd/user/ubuntu-touch-session.target.wants/deskshell.service"
# Earlier it was wanted by the Lomiri services themselves.
for t in lomiri-full-greeter lomiri-full-shell; do
    rm -f "$OV/usr/lib/systemd/user/$t.service.wants/deskshell.service"
    rmdir "$OV/usr/lib/systemd/user/$t.service.wants" 2>/dev/null || true
done
# Qt Wayland pieces the image lacks. They must match the image's Qt exactly
# (private ABI): Qt 5.15.13 from noble, Qt 6.10.2 from UBports. Everything
# they depend on (Qt base, libqt5waylandclient5, libqt6waylandclient6,
# libwayland-*) is already in the image.
TMP=$(mktemp -d)
for spec in libqt5waylandcompositor5:5.15.13 qml-module-qtwayland-compositor:5.15.13 \
            qtwayland5:5.15.13 \
            libqt6waylandcompositor6:6.10.2 libqt6wlshellintegration6:6.10.2 \
            qt6-wayland:6.10.2; do
    pkg=${spec%%:*}
    ver=${spec#*:}
    deb=$(ls "$SR"/debs/${pkg}_${ver}*_arm64.deb 2>/dev/null | head -1)
    if [ -z "$deb" ]; then
        echo "missing ${pkg} ${ver} in $SR/debs (tools/mksysroot.py sysroot $pkg)" >&2
        exit 1
    fi
    dpkg-deb -x "$deb" "$TMP"
done
cp -a "$TMP/usr/lib/." "$OV/usr/lib/"
rm -rf "$TMP"
echo "installed into $OV"
