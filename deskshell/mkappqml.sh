#!/bin/sh
# deskshell/mkappqml.sh DIR: the QML directory deskshell puts first in its
# Qt 5 apps' QML2_IMPORT_PATH (deskapi.cpp), so they do not vibrate the phone.
#
# Lomiri's toolkit (Qt 5) loads its haptics from the Lomiri.Components
# module's own directory (1.1/Haptics.qml next to its qmldir), so a whole
# module is needed: symbolic links to every entry of the real one, except a
# silent 1.1/Haptics.qml (appqml/Haptics.qml). deskshell checks at run time
# that the entries still match the image's module and leaves it out if not;
# tools/check-image.py checks it in a built image.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=$1
M=/usr/lib/aarch64-linux-gnu/qt5/qml/Lomiri/Components
A=$OUT/Lomiri/Components
rm -rf "$OUT"
install -d "$A/1.1"
for e in 1.0 1.2 1.3 artwork Extras Labs libLomiriComponents.so ListItems Pickers \
         plugins.qmltypes Popups qmldir Styles Themes; do
    ln -s "$M/$e" "$A/$e"
done
for f in Button.qml Icon.qml LomiriColors.qml ProgressBar.qml; do
    ln -s "$M/1.1/$f" "$A/1.1/$f"
done
install -m644 "$HERE/appqml/Haptics.qml" "$A/1.1/Haptics.qml"
