#!/bin/sh
# Install deskstream (built with `make`) and its phone-side pieces into the
# device overlay of oneplus-instantnoodle.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
OV=${1:-$HERE/../oneplus-instantnoodle/overlay/system}
STRIP=$HERE/../oneplus-instantnoodle/workdir/downloads/linux-x86/clang-r450784e/bin/llvm-strip

make -C "$HERE" deskstream
install -d "$OV/usr/libexec/deskstream" "$OV/usr/share/deskstream/www" \
    "$OV/usr/lib/systemd/system/multi-user.target.wants" \
    "$OV/usr/share/lomiri-system-settings/qml-plugins/remote-desktop" \
    "$OV/usr/share/lomiri-system-settings/qml-plugins/battery"
"$STRIP" -o "$OV/usr/libexec/deskstream/deskstream" "$HERE/deskstream"
chmod 755 "$OV/usr/libexec/deskstream/deskstream"
install -m644 "$HERE"/www/* "$OV/usr/share/deskstream/www/"
install -m644 "$HERE/data/deskstream.service" "$OV/usr/lib/systemd/system/"
ln -sf ../deskstream.service "$OV/usr/lib/systemd/system/multi-user.target.wants/deskstream.service"
# Settings: "Desktop on PC" page, Battery > Charging.
install -m644 "$HERE/settings/remote-desktop.settings" "$OV/usr/share/lomiri-system-settings/"
install -m644 "$HERE/settings/remote-desktop/PageComponent.qml" "$HERE/settings/remote-desktop/EntryComponent.qml" \
    "$OV/usr/share/lomiri-system-settings/qml-plugins/remote-desktop/"
install -d "$OV/usr/share/lomiri-system-settings/qml-plugins/usb"
install -m644 "$HERE/settings/usb/PageComponent.qml" "$OV/usr/share/lomiri-system-settings/qml-plugins/usb/"
install -m644 "$HERE/settings/battery/PageComponent.qml" "$HERE/settings/battery/ChargingPage.qml" \
    "$OV/usr/share/lomiri-system-settings/qml-plugins/battery/"
# The first scheme put the PC desktop inside the phone's shell (Lomiri QML
# overrides, patched qtmir and system compositor). deskshell replaced it:
# make sure none of that is left in the overlay.
for f in usr/share/lomiri/ShellScreen.qml usr/share/lomiri/Shell.qml \
         usr/share/lomiri/OrientedShell.qml usr/share/lomiri/Stage.qml \
         usr/share/lomiri/Stage/Stage.qml usr/share/lomiri/Stage/WindowStateSaver.qml \
         usr/lib/aarch64-linux-gnu/libqt5mir1server.so.1 usr/sbin/lomiri-system-compositor; do
    rm -f "$OV/$f"
done
rmdir "$OV/usr/share/lomiri/Stage" "$OV/usr/share/lomiri" 2>/dev/null || true
# Messages: bottom edge survives column changes (desktop start-up crash).
install -d "$OV/usr/share/lomiri-messaging-app"
install -m644 "$HERE/apps/messaging-app/new/MainPage.qml" \
    "$HERE/apps/messaging-app/new/MessagingBottomEdge.qml" "$OV/usr/share/lomiri-messaging-app/"
echo "installed into $OV"
