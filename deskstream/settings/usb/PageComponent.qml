/*
 * System Settings > USB (instantnoodle).
 *
 * Replaces the stock page, which only knows charging, file transfer and
 * tethering, with one that also offers the network for "Desktop on PC"
 * (NCM) and USB debugging. The mode is changed through deskstream's local
 * API (127.0.0.1:8444, token in /run/deskstream/ui-token), which talks to
 * usb-moded as root and accepts only these modes.
 */

import QtQuick 2.12
import SystemSettings 1.0
import SystemSettings.ListItems 1.0 as SettingsListItems
import Lomiri.Components 1.3

ItemPage {
    id: root

    title: i18n.tr("USB")
    flickable: flick

    property string token: ""
    property string current: ""   // in use now ("undefined" without a cable)
    property string saved: ""     // chosen for the next connection
    property bool serviceDown: false
    property bool busy: false

    readonly property string choice: saved !== "" ? saved : current
    readonly property string baseMode: choice.replace(/_adb$/, "")
    readonly property bool adb: /_adb$/.test(choice)

    function request(method, body) {
        var xhr = new XMLHttpRequest();
        xhr.onreadystatechange = function() {
            if (xhr.readyState !== XMLHttpRequest.DONE)
                return;
            root.busy = false;
            if (xhr.status === 200) {
                var st = JSON.parse(xhr.responseText);
                root.current = st.mode;
                root.saved = st.saved;
                root.serviceDown = false;
            } else {
                root.serviceDown = true;
                if (xhr.status === 401)
                    root.token = "";
            }
        };
        xhr.open(method, "http://127.0.0.1:8444/local/usb");
        xhr.setRequestHeader("Authorization", "Bearer " + root.token);
        xhr.send(body || "");
    }

    function refresh() {
        if (root.token.length === 64) {
            request("GET");
            return;
        }
        var xhr = new XMLHttpRequest();
        xhr.onreadystatechange = function() {
            if (xhr.readyState !== XMLHttpRequest.DONE)
                return;
            var t = xhr.responseText.trim();
            if (t.length === 64) {
                root.token = t;
                request("GET");
            } else {
                root.serviceDown = true;
            }
        };
        xhr.open("GET", "file:///run/deskstream/ui-token");
        xhr.send();
    }

    function choose(mode, withAdb) {
        root.busy = true;
        request("POST", mode + (withAdb ? "_adb" : ""));
    }

    Timer {
        interval: 3000
        repeat: true
        running: root.visible
        triggeredOnStart: true
        onTriggered: if (!root.busy) root.refresh()
    }

    Flickable {
        id: flick
        anchors.fill: parent
        contentHeight: column.childrenRect.height
        boundsBehavior: (contentHeight > root.height) ? Flickable.DragAndOvershootBounds
                                                      : Flickable.StopAtBounds

        Column {
            id: column
            anchors.left: parent.left
            anchors.right: parent.right

            ListItem {
                visible: root.serviceDown
                height: downLayout.height + (divider.visible ? divider.height : 0)
                ListItemLayout {
                    id: downLayout
                    title.text: i18n.tr("USB settings are not available.")
                    title.color: theme.palette.normal.negative
                    subtitle.text: i18n.tr("The deskstream service, which changes USB modes, is not running.")
                    subtitle.wrapMode: Text.WordWrap
                }
            }

            SettingsItemTitle {
                text: i18n.tr("When a cable is connected, use USB for")
            }

            Repeater {
                model: [
                    { mode: "mtp", title: i18n.tr("File transfer"),
                      text: i18n.tr("The computer sees the phone's storage: photos, music, documents.") },
                    { mode: "desktop", title: i18n.tr("Desktop on PC"),
                      text: i18n.tr("A network over the cable to open the phone desktop in a browser. Works with Windows, Mac, iPad and Linux. Addresses are in Desktop on PC.") },
                    { mode: "rndis", title: i18n.tr("Share internet"),
                      text: i18n.tr("The computer uses the phone's mobile data or Wi-Fi (USB tethering). Windows and Linux.") },
                    { mode: "charging_only", title: i18n.tr("Charging only"),
                      text: i18n.tr("Nothing is shared with the computer.") }
                ]

                delegate: ListItem {
                    height: layout.height + (divider.visible ? divider.height : 0)
                    enabled: !root.serviceDown && !root.busy
                    objectName: "usbMode_" + modelData.mode
                    onClicked: root.choose(modelData.mode, root.adb)

                    ListItemLayout {
                        id: layout
                        title.text: modelData.title
                        subtitle.text: modelData.text
                        subtitle.wrapMode: Text.WordWrap
                        subtitle.maximumLineCount: 4

                        Icon {
                            SlotsLayout.position: SlotsLayout.Trailing
                            width: units.gu(2.5)
                            height: width
                            name: "tick"
                            visible: root.baseMode === modelData.mode
                        }
                    }
                }
            }

            SettingsItemTitle {
                text: i18n.tr("Developers")
            }

            ListItem {
                height: adbLayout.height + (divider.visible ? divider.height : 0)
                enabled: !root.serviceDown && !root.busy && root.baseMode !== ""
                ListItemLayout {
                    id: adbLayout
                    title.text: i18n.tr("USB debugging (ADB)")
                    subtitle.text: i18n.tr("Lets a computer with adb access this phone. Only turn it on when you need it.")
                    subtitle.wrapMode: Text.WordWrap
                    subtitle.maximumLineCount: 3
                    Switch {
                        SlotsLayout.position: SlotsLayout.Trailing
                        checked: root.adb
                        onTriggered: root.choose(root.baseMode, checked)
                    }
                }
            }

            ListItem {
                height: nowLayout.height
                divider.visible: false
                ListItemLayout {
                    id: nowLayout
                    subtitle.text: root.current === "" || root.current === "undefined"
                                   ? i18n.tr("No cable connected. The choice applies when you plug one in.")
                                   : i18n.tr("In use now: %1").arg(root.current)
                    subtitle.wrapMode: Text.WordWrap
                }
            }
        }
    }
}
