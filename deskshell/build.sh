#!/bin/sh
# Cross-build deskshell with the port's clang and sysroot; moc from
# tools/hostqt (host Qt 5.15 moc, same output revision as the phone's Qt).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
T=$HERE/..
SR=$T/sysroot
Q=$SR/usr/include/aarch64-linux-gnu/qt5
MOC=$T/tools/hostqt/root/usr/lib/qt5/bin/moc
mkdir -p "$HERE/gen"
LD_LIBRARY_PATH=$T/tools/hostqt/root/usr/lib/x86_64-linux-gnu \
    $MOC -I"$Q" -I"$Q/QtCore" "$HERE/deskapi.h" -o "$HERE/gen/moc_deskapi.cpp"
LD_LIBRARY_PATH=$T/tools/hostqt/root/usr/lib/x86_64-linux-gnu \
    $MOC -I"$Q" -I"$Q/QtCore" -I"$Q/QtWaylandCompositor" "$HERE/deskcompositor.h" \
    -o "$HERE/gen/moc_deskcompositor.cpp"
LD_LIBRARY_PATH=$T/tools/hostqt/root/usr/lib/x86_64-linux-gnu \
    $MOC -I"$Q" -I"$Q/QtCore" "$HERE/audio.h" -o "$HERE/gen/moc_audio.cpp"
LD_LIBRARY_PATH=$T/tools/hostqt/root/usr/lib/x86_64-linux-gnu \
    $MOC -I"$Q" -I"$Q/QtCore" "$HERE/sysmon.h" -o "$HERE/gen/moc_sysmon.cpp"
CLANG=$T/oneplus-instantnoodle/workdir/downloads/linux-x86/clang-r450784e/bin/clang
$CLANG --target=aarch64-linux-gnu --sysroot=$SR -O2 -fPIC -c "$HERE/seatname.c" -o "$HERE/gen/seatname.o"
$CLANG++ --target=aarch64-linux-gnu --sysroot=$SR -fuse-ld=lld -std=c++17 -O2 -fPIC \
    -I"$HERE" -I$Q -I$Q/QtCore -I$Q/QtGui -I$Q/QtQml -I$Q/QtQuick -I$Q/QtWaylandCompositor \
    -o "$HERE/deskshell" "$HERE/main.cpp" "$HERE/deskapi.cpp" "$HERE/gen/moc_deskapi.cpp" "$HERE/gen/moc_deskcompositor.cpp" \
    "$HERE/audio.cpp" "$HERE/gen/moc_audio.cpp" \
    "$HERE/sysmon.cpp" "$HERE/gen/moc_sysmon.cpp" \
    "$HERE/gen/seatname.o" \
    -lQt5WaylandCompositor -lQt5Quick -lQt5Qml -lQt5QmlModels -lQt5Gui -lQt5Core \
    -lwayland-server -lxkbcommon -lEGL -lGLESv2 -ldl
# Preload for Qt 6 apps: OpenGL ES instead of desktop OpenGL (glesonly.c).
$CLANG --target=aarch64-linux-gnu --sysroot=$SR -fuse-ld=lld -O2 -shared -fPIC -Wall \
    -o "$HERE/libdeskshell-glesonly.so" "$HERE/glesonly.c" -ldl
