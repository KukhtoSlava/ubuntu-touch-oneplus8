import QtQuick 2.15

Rectangle {
    id: panel
    property int gu: 10
    property int battery: -1
    property bool charging: false
    signal menuRequested()
    signal systemMonitorRequested()

    color: "#dd2b1828"

    MouseArea {
        id: menuMouse
        objectName: "appMenuButton"
        width: 6 * panel.gu
        height: parent.height
        hoverEnabled: true
        onClicked: panel.menuRequested()

        Rectangle {
            anchors.fill: parent
            color: menuMouse.pressed ? "#55ffffff" : (menuMouse.containsMouse ? "#22ffffff" : "transparent")
        }
        Rectangle {
            anchors.centerIn: parent
            width: 2 * panel.gu
            height: width
            radius: width / 2
            color: "#E95420"
            Image {
                anchors.centerIn: parent
                width: parent.width * 0.75
                height: width
                sourceSize: Qt.size(width, height)
                source: "file:///usr/share/lomiri/Launcher/graphics/home.svg"
            }
        }
    }

    Row {
        anchors.right: parent.right
        anchors.rightMargin: 1.5 * panel.gu
        anchors.verticalCenter: parent.verticalCenter
        spacing: 1.5 * panel.gu

        Item {
            width: 2.4 * panel.gu
            height: 2.1 * panel.gu

            Rectangle {
                anchors.fill: parent
                radius: 0.3 * panel.gu
                color: sysmonMouse.pressed ? "#55ffffff" : (sysmonMouse.containsMouse ? "#22ffffff" : "transparent")
            }
            Canvas {
                id: chartIcon
                anchors.centerIn: parent
                width: 1.55 * panel.gu
                height: 1.25 * panel.gu
                onPaint: {
                    var ctx = getContext("2d")
                    ctx.reset()
                    ctx.strokeStyle = "white"
                    ctx.lineWidth = Math.max(1, 0.14 * panel.gu)
                    ctx.lineJoin = "round"
                    ctx.beginPath()
                    ctx.moveTo(0, height * 0.75)
                    ctx.lineTo(width * 0.27, height * 0.45)
                    ctx.lineTo(width * 0.48, height * 0.63)
                    ctx.lineTo(width * 0.72, height * 0.18)
                    ctx.lineTo(width, height * 0.36)
                    ctx.stroke()
                }
            }
            MouseArea {
                id: sysmonMouse
                objectName: "sysmonButton"
                anchors.fill: parent
                hoverEnabled: true
                onClicked: panel.systemMonitorRequested()
            }
        }

        Text {
            text: panel.charging ? "⚡" : ""
            color: "white"
            font.family: "Ubuntu"
            font.pixelSize: 1.25 * panel.gu
        }
        Text {
            text: panel.battery < 0 ? "—%" : panel.battery + "%"
            color: "white"
            font.family: "Ubuntu"
            font.pixelSize: 1.25 * panel.gu
        }
        Text {
            id: clock
            property date now: new Date()
            text: Qt.formatTime(now, "hh:mm")
            color: "white"
            font.family: "Ubuntu"
            font.pixelSize: 1.25 * panel.gu

            Timer {
                interval: 60000 - (Date.now() % 60000)
                running: true
                repeat: false
                onTriggered: {
                    clock.now = new Date()
                    interval = 60000
                    repeat = true
                    restart()
                }
            }
        }
    }
}
