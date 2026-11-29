/*
 * System Settings > Desktop on PC (instantnoodle / deskstream).
 *
 * Explains how to open the phone's desktop in a browser, answers pending
 * requests, lists trusted browsers and turns the feature on or off. Talks
 * to deskstream's local API (127.0.0.1:8444) with the token from
 * /run/deskstream/ui-token, which only the phone user can read.
 */

import QtQuick 2.12
import SystemSettings 1.0
import SystemSettings.ListItems 1.0 as SettingsListItems
import Lomiri.Components 1.3

ItemPage {
    id: root

    title: i18n.tr("Desktop on PC")
    flickable: flick

    property string token: ""
    property var status: null
    property bool serviceDown: false
    property string copied: ""

    function api(method, path, body, done) {
        var xhr = new XMLHttpRequest();
        xhr.onreadystatechange = function() {
            if (xhr.readyState !== XMLHttpRequest.DONE)
                return;
            if (xhr.status === 200) {
                root.status = JSON.parse(xhr.responseText);
                root.serviceDown = false;
            } else {
                root.serviceDown = true;
                if (xhr.status === 401)
                    root.token = ""; // service restarted: read the new token
            }
            if (done)
                done();
        };
        xhr.open(method, "http://127.0.0.1:8444" + path);
        xhr.setRequestHeader("Authorization", "Bearer " + root.token);
        xhr.send(body || "");
    }

    function refresh() {
        if (root.token.length === 64) {
            api("GET", "/local/status");
            return;
        }
        var xhr = new XMLHttpRequest();
        xhr.onreadystatechange = function() {
            if (xhr.readyState !== XMLHttpRequest.DONE)
                return;
            var t = xhr.responseText.trim();
            if (t.length === 64) {
                root.token = t;
                api("GET", "/local/status");
            } else {
                root.serviceDown = true;
            }
        };
        xhr.open("GET", "file:///run/deskstream/ui-token");
        xhr.send();
    }

    function since(unixTime) {
        var mins = Math.round((Date.now() / 1000 - unixTime) / 60);
        if (mins < 2)
            return i18n.tr("Used just now");
        if (mins < 60)
            return i18n.tr("Used %1 minutes ago").arg(mins);
        var hours = Math.round(mins / 60);
        if (hours < 48)
            return i18n.tr("Used %1 hours ago").arg(hours);
        return i18n.tr("Used %1 days ago").arg(Math.round(hours / 24));
    }

    Timer {
        interval: 2000
        repeat: true
        running: root.visible
        triggeredOnStart: true
        onTriggered: root.refresh()
    }

    // Hidden editor used for the clipboard.
    TextEdit {
        id: clip
        visible: false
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
                height: introLayout.height + (divider.visible ? divider.height : 0)
                ListItemLayout {
                    id: introLayout
                    title.text: i18n.tr("Use the phone as a computer")
                    subtitle.text: i18n.tr("Open a full desktop with windows, mouse and keyboard in a browser on a computer, a Mac or a tablet. The phone screen keeps working as a phone.")
                    subtitle.wrapMode: Text.WordWrap
                    subtitle.maximumLineCount: 6
                }
            }

            SettingsListItems.Standard {
                text: i18n.tr("Desktop on PC")
                enabled: root.status !== null
                Switch {
                    objectName: "remoteDesktopSwitch"
                    checked: root.status !== null && root.status.enabled
                    onTriggered: root.api("POST", "/local/enable", checked ? "1" : "0")
                }
            }

            ListItem {
                visible: root.serviceDown
                height: downLayout.height + (divider.visible ? divider.height : 0)
                ListItemLayout {
                    id: downLayout
                    title.text: i18n.tr("The desktop service is not running.")
                    title.color: theme.palette.normal.negative
                    subtitle.text: i18n.tr("Restart the phone. If this stays, the deskstream service failed to start.")
                    subtitle.wrapMode: Text.WordWrap
                    subtitle.maximumLineCount: 3
                }
            }

            // A request waiting for an answer (also shown as a notification).
            Column {
                anchors.left: parent.left
                anchors.right: parent.right
                visible: root.status !== null && root.status.pending !== null

                SettingsItemTitle {
                    text: i18n.tr("Waiting for your answer")
                }

                ListItem {
                    height: pendingLayout.height + (divider.visible ? divider.height : 0)
                    ListItemLayout {
                        id: pendingLayout
                        property var p: root.status && root.status.pending ? root.status.pending
                                                                           : ({ name: "", ip: "", code: "" })
                        title.text: i18n.tr("%1 (%2)").arg(p.name).arg(p.ip)
                        subtitle.text: i18n.tr("It shows the code %1. Allow it only if this is your device.").arg(p.code)
                        subtitle.wrapMode: Text.WordWrap
                        subtitle.maximumLineCount: 3
                    }
                }

                Row {
                    anchors.right: parent.right
                    anchors.rightMargin: units.gu(2)
                    spacing: units.gu(1)
                    height: units.gu(6)

                    Button {
                        anchors.verticalCenter: parent.verticalCenter
                        text: i18n.tr("Deny")
                        onClicked: root.api("POST", "/local/deny?id=" + root.status.pending.id)
                    }
                    Button {
                        anchors.verticalCenter: parent.verticalCenter
                        text: i18n.tr("Allow")
                        color: theme.palette.normal.positive
                        onClicked: root.api("POST", "/local/approve?id=" + root.status.pending.id)
                    }
                }
            }

            SettingsItemTitle {
                text: i18n.tr("How to connect")
                visible: root.status !== null && root.status.enabled
            }

            Repeater {
                model: root.status !== null && root.status.enabled ? [
                    { title: i18n.tr("1. Put both on one network"),
                      text: i18n.tr("Same Wi-Fi: nothing to do. No shared network (another Wi-Fi, mobile data, a café): turn on Hotspot on this phone and join it from the computer. Or connect a USB cable.") },
                    { title: i18n.tr("2. Open the address in a browser"),
                      text: i18n.tr("Use the address below for the way you are connected, in Chrome, Edge, Firefox or Safari 17 or newer. Tap an address to copy it.") },
                    { title: i18n.tr("3. Accept the certificate once"),
                      text: i18n.tr("The browser warns that the connection is not private, because the phone made its own certificate. Choose Advanced, then continue to the site.") },
                    { title: i18n.tr("4. Allow the computer here"),
                      text: i18n.tr("Choose “Ask the phone” in the browser, then tap Allow in the notification on this phone. Both show the same code. The browser is remembered after that.") },
                    { title: i18n.tr("Tip"),
                      text: i18n.tr("Use full screen in the browser so that all keys, Esc included, reach the phone. The phone screen stays a phone and can be locked; the desktop keeps running.") }
                ] : []

                delegate: ListItem {
                    height: stepLayout.height
                    divider.visible: false
                    ListItemLayout {
                        id: stepLayout
                        title.text: modelData.title
                        title.font.weight: Font.Medium
                        subtitle.text: modelData.text
                        subtitle.wrapMode: Text.WordWrap
                        subtitle.maximumLineCount: 6
                    }
                }
            }

            SettingsItemTitle {
                text: i18n.tr("Addresses")
                visible: root.status !== null && root.status.enabled
            }

            Repeater {
                model: root.status !== null && root.status.enabled ? root.status.addresses : []

                delegate: ListItem {
                    height: addrLayout.height + (divider.visible ? divider.height : 0)
                    onClicked: {
                        clip.text = modelData.url;
                        clip.selectAll();
                        clip.copy();
                        root.copied = modelData.url;
                    }
                    ListItemLayout {
                        id: addrLayout
                        title.text: modelData.url
                        subtitle.text: root.copied === modelData.url
                                       ? i18n.tr("Copied")
                                       : modelData.kind === "wifi" ? i18n.tr("Wi-Fi network")
                                       : modelData.kind === "hotspot" ? i18n.tr("This phone's hotspot")
                                       : modelData.kind === "usb" ? i18n.tr("USB cable")
                                       : modelData.interface
                        Icon {
                            SlotsLayout.position: SlotsLayout.First
                            width: units.gu(3)
                            height: width
                            name: modelData.kind === "usb" ? "stock_usb"
                                  : modelData.kind === "wifi" ? "network-wifi-symbolic"
                                  : "network-wired-symbolic"
                        }
                        Icon {
                            SlotsLayout.position: SlotsLayout.Trailing
                            width: units.gu(2.5)
                            height: width
                            name: "edit-copy"
                        }
                    }
                }
            }

            ListItem {
                visible: root.status !== null && root.status.enabled && root.status.addresses.length === 0
                height: noNetLayout.height + (divider.visible ? divider.height : 0)
                ListItemLayout {
                    id: noNetLayout
                    title.text: i18n.tr("No network")
                    subtitle.text: i18n.tr("Connect to Wi-Fi, turn on Hotspot or plug in a USB cable to get an address.")
                    subtitle.wrapMode: Text.WordWrap
                }
            }

            SettingsItemTitle {
                text: i18n.tr("Connected now")
                visible: root.status !== null && root.status.viewers.length > 0
            }

            Repeater {
                model: root.status !== null ? root.status.viewers : []
                delegate: SettingsListItems.SingleValue {
                    text: modelData.name
                    value: modelData.ip
                }
            }

            SettingsItemTitle {
                text: i18n.tr("Trusted devices")
                visible: root.status !== null && root.status.devices.length > 0
            }

            Repeater {
                model: root.status !== null ? root.status.devices : []

                delegate: ListItem {
                    height: devLayout.height + (divider.visible ? divider.height : 0)
                    ListItemLayout {
                        id: devLayout
                        title.text: modelData.name
                        subtitle.text: root.since(modelData.lastSeen) + " · " + modelData.ip
                        Button {
                            SlotsLayout.position: SlotsLayout.Trailing
                            text: i18n.tr("Forget")
                            onClicked: root.api("POST", "/local/forget?id=" + modelData.id)
                        }
                    }
                }
            }

            ListItem {
                visible: root.status !== null && root.status.devices.length > 0
                height: forgetNote.height
                divider.visible: false
                ListItemLayout {
                    id: forgetNote
                    subtitle.text: i18n.tr("A forgotten device has to ask again and be allowed on the phone.")
                    subtitle.wrapMode: Text.WordWrap
                    subtitle.maximumLineCount: 3
                }
            }
        }
    }
}
