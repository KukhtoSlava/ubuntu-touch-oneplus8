import QtQuick 2.15

Item {
    id: menu
    objectName: "appMenu"
    property int gu: 10
    property var apps: []
    property string query: search.text
    signal launchRequested(string appId)
    signal closeRequested()

    function open() {
        visible = true
        search.text = ""
        search.forceActiveFocus()
    }

    function close() {
        visible = false
        closeRequested()
    }

    function matches(app) {
        var q = query.trim().toLowerCase()
        return q.length === 0 || String(app.name).toLowerCase().indexOf(q) >= 0 ||
                String(app.appId).toLowerCase().indexOf(q) >= 0
    }

    function rebuild() {
        if (!filteredApps)
            return
        filteredApps.clear()
        for (var i = 0; i < apps.length; ++i)
            if (matches(apps[i]))
                filteredApps.append({ appId: String(apps[i].appId),
                                      name: String(apps[i].name),
                                      icon: String(apps[i].icon || "") })
    }

    onAppsChanged: rebuild()
    onQueryChanged: rebuild()
    Component.onCompleted: rebuild()

    visible: false

    Rectangle {
        anchors.fill: parent
        color: "#b83b1934"
        MouseArea { anchors.fill: parent; onClicked: menu.close() }
    }

    Rectangle {
        anchors.fill: parent
        anchors.leftMargin: 8 * menu.gu
        anchors.rightMargin: 3 * menu.gu
        anchors.topMargin: 4 * menu.gu
        anchors.bottomMargin: 3 * menu.gu
        color: "#f7f7f7"
        radius: 0.6 * menu.gu

        TextInput {
            id: search
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 2 * menu.gu
            height: 3.4 * menu.gu
            leftPadding: 1.1 * menu.gu
            rightPadding: leftPadding
            verticalAlignment: TextInput.AlignVCenter
            color: "#2b1828"
            selectionColor: "#E95420"
            selectedTextColor: "white"
            font.family: "Ubuntu"
            font.pixelSize: 1.4 * menu.gu
            clip: true
            Keys.onEscapePressed: menu.close()
            Keys.onReturnPressed: {
                if (filteredApps.count > 0) {
                    menu.launchRequested(filteredApps.get(0).appId)
                    menu.close()
                }
            }

            Text {
                anchors.fill: parent
                verticalAlignment: Text.AlignVCenter
                text: "Search applications…"
                color: "#777777"
                font: search.font
                visible: search.text.length === 0
            }
            Rectangle {
                anchors.fill: parent
                z: -1
                radius: 0.35 * menu.gu
                color: "white"
                border.color: search.activeFocus ? "#E95420" : "#c9c9c9"
                border.width: search.activeFocus ? 2 : 1
            }
        }

        GridView {
            id: grid
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: search.bottom
            anchors.bottom: parent.bottom
            anchors.margins: 1.3 * menu.gu
            cellWidth: 12 * menu.gu
            cellHeight: 9 * menu.gu
            clip: true
            model: ListModel { id: filteredApps }

            delegate: Item {
                width: grid.cellWidth
                height: grid.cellHeight
                Rectangle {
                    anchors.fill: parent
                    anchors.margins: 0.4 * menu.gu
                    radius: 0.5 * menu.gu
                    color: appMouse.pressed ? "#22E95420" : (appMouse.containsMouse ? "#12000000" : "transparent")
                }
                Image {
                    id: menuIcon
                    anchors.horizontalCenter: parent.horizontalCenter
                    anchors.top: parent.top
                    anchors.topMargin: 0.9 * menu.gu
                    width: 5 * menu.gu
                    height: width
                    source: icon
                    fillMode: Image.PreserveAspectFit
                    sourceSize.width: width
                    sourceSize.height: height
                    asynchronous: true
                    visible: status === Image.Ready
                }
                Rectangle {
                    anchors.centerIn: menuIcon
                    width: menuIcon.width
                    height: width
                    radius: 0.8 * menu.gu
                    color: "#5E2750"
                    visible: !menuIcon.visible
                    Text {
                        anchors.centerIn: parent
                        text: String(name || "?").charAt(0).toUpperCase()
                        color: "white"
                        font.family: "Ubuntu"
                        font.bold: true
                        font.pixelSize: 2.4 * menu.gu
                    }
                }
                Text {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    anchors.bottomMargin: 0.6 * menu.gu
                    text: name
                    color: "#2b1828"
                    horizontalAlignment: Text.AlignHCenter
                    elide: Text.ElideRight
                    font.family: "Ubuntu"
                    font.pixelSize: 1.15 * menu.gu
                }
                MouseArea {
                    id: appMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    onClicked: {
                        menu.launchRequested(appId)
                        menu.close()
                    }
                }
            }
        }
    }
}
