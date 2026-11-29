// deskshell: apps on the PC desktop do not vibrate the phone.
//
// Every Lomiri button plays a haptic tick through Lomiri.Components'
// 1.1/Haptics.qml. deskshell's Qt 5 apps import a copy of that module made
// of links to the real one (mkappqml.sh, deskapi.cpp) with this silent file
// in its place; the same apps on the phone's screen keep the toolkit's own.
import QtQml 2.2

QtObject {
    readonly property bool enabled: false
    property QtObject effect: null

    function play(customEffect) {
    }
}
