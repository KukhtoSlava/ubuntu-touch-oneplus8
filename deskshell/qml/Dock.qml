import QtQuick 2.15

Rectangle {
    id: dock
    property int gu: 10
    property var entries: []
    property string hoverName: ""
    property real hoverY: 0
    signal appClicked(string appId)
    signal menuRequested()

    color: "#e6261725"

    // The Ubuntu button (Lomiri's "BFB"): opens the list of all apps.
    Rectangle {
        id: bfb
        objectName: "dockAppsButton"
        width: dock.width
        height: dock.width
        color: bfbMouse.pressed ? "#c7461b" : (bfbMouse.containsMouse ? "#f06a3c" : "#E95420")
        Image {
            anchors.centerIn: parent
            width: parent.width * 0.6
            height: width
            sourceSize: Qt.size(width, height)
            source: "file:///usr/share/lomiri/Launcher/graphics/home.svg"
        }
        MouseArea {
            id: bfbMouse
            anchors.fill: parent
            hoverEnabled: true
            onClicked: dock.menuRequested()
            onContainsMouseChanged: {
                if (containsMouse) {
                    dock.hoverName = qsTr("Applications")
                    dock.hoverY = bfb.height / 2
                } else if (dock.hoverName === qsTr("Applications")) {
                    dock.hoverName = ""
                }
            }
        }
    }

    Flickable {
        anchors.fill: parent
        anchors.topMargin: bfb.height + 0.6 * dock.gu
        anchors.bottomMargin: 0.6 * dock.gu
        contentHeight: icons.height
        clip: true
        boundsBehavior: Flickable.StopAtBounds

        Column {
            id: icons
            width: parent.width
            spacing: 0.4 * dock.gu

            Repeater {
                model: dock.entries

                Item {
                    id: tile
                    width: icons.width
                    height: 5.4 * dock.gu
                    property var entry: modelData

                    Rectangle {
                        anchors.fill: parent
                        anchors.margins: 0.25 * dock.gu
                        radius: 0.5 * dock.gu
                        color: iconMouse.pressed ? "#55ffffff" : (iconMouse.containsMouse ? "#2cffffff" : "transparent")
                    }

                    Image {
                        id: appIcon
                        anchors.centerIn: parent
                        width: 4 * dock.gu
                        height: width
                        source: tile.entry.icon || ""
                        sourceSize.width: width
                        sourceSize.height: height
                        fillMode: Image.PreserveAspectFit
                        asynchronous: true
                        visible: status === Image.Ready
                    }
                    Rectangle {
                        anchors.centerIn: parent
                        width: 3.8 * dock.gu
                        height: width
                        radius: 0.7 * dock.gu
                        color: "#5E2750"
                        visible: !appIcon.visible
                        Text {
                            anchors.centerIn: parent
                            text: (tile.entry.name || "?").charAt(0).toUpperCase()
                            color: "white"
                            font.family: "Ubuntu"
                            font.bold: true
                            font.pixelSize: 2 * dock.gu
                        }
                    }

                    Rectangle {
                        width: 0.55 * dock.gu
                        height: width
                        radius: width / 2
                        anchors.left: parent.left
                        anchors.leftMargin: 0.15 * dock.gu
                        anchors.verticalCenter: parent.verticalCenter
                        color: tile.entry.focused ? "#E95420" : "white"
                        visible: tile.entry.running
                    }

                    Rectangle {
                        anchors.centerIn: parent
                        width: 4 * dock.gu
                        height: width
                        radius: width / 2
                        color: "transparent"
                        border.color: "#E95420"
                        border.width: 0.25 * dock.gu
                        visible: tile.entry.starting
                        opacity: pulse.up ? 1 : 0.35
                        Behavior on opacity { NumberAnimation { duration: 160 } }
                        Timer {
                            id: pulse
                            property bool up: false
                            interval: 320
                            repeat: true
                            running: tile.entry.starting
                            onTriggered: up = !up
                        }
                    }

                    MouseArea {
                        id: iconMouse
                        objectName: "dock-" + tile.entry.appId
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: dock.appClicked(tile.entry.appId)
                        onEntered: {
                            dock.hoverName = tile.entry.name
                            dock.hoverY = tile.mapToItem(dock, 0, tile.height / 2).y
                        }
                        onExited: if (dock.hoverName === tile.entry.name) dock.hoverName = ""
                    }
                }
            }
        }
    }

    Rectangle {
        z: 20
        visible: dock.hoverName.length > 0
        x: dock.width + 0.5 * dock.gu
        y: Math.max(0, Math.min(dock.height - height, dock.hoverY - height / 2))
        width: tipText.implicitWidth + 1.6 * dock.gu
        height: 2.8 * dock.gu
        radius: 0.35 * dock.gu
        color: "#ee2b1828"
        Text {
            id: tipText
            anchors.centerIn: parent
            text: dock.hoverName
            color: "white"
            font.family: "Ubuntu"
            font.pixelSize: 1.15 * dock.gu
        }
    }
}
