/*
 * Battery > Charging: how far to charge while on the cable.
 *
 * instantnoodle (OnePlus 8) addition to the battery plugin. The choice is
 * written to CONF and applied by /usr/libexec/instantnoodle/charge-control
 * (charge-control-apply.path reacts to the change); its current state is
 * read back from /run/charge-control.state.
 */

import QtQuick 2.12
import Qt.labs.settings 1.0
import SystemSettings 1.0
import SystemSettings.ListItems 1.0 as SettingsListItems
import Lomiri.Components 1.3

ItemPage {
    id: root

    title: i18n.tr("Charging")
    flickable: flick

    Settings {
        id: charging
        // Parsed (never sourced) by charge-control as root.
        fileName: "/home/phablet/.config/instantnoodle/charging.conf"
        property string mode: "daily"
        property double fullOnce: 0
    }

    property var status: ({})

    function readStatus() {
        var xhr = new XMLHttpRequest();
        xhr.onreadystatechange = function() {
            if (xhr.readyState !== XMLHttpRequest.DONE)
                return;
            var st = {};
            var lines = xhr.responseText.split("\n");
            for (var i = 0; i < lines.length; i++) {
                var eq = lines[i].indexOf("=");
                if (eq > 0)
                    st[lines[i].slice(0, eq)] = lines[i].slice(eq + 1);
            }
            root.status = st;
        };
        xhr.open("GET", "file:///run/charge-control.state");
        xhr.send();
    }

    Timer {
        interval: 2000
        repeat: true
        running: root.visible
        triggeredOnStart: true
        onTriggered: root.readStatus()
    }

    readonly property bool plugged: status.plugged === "1"

    function statusText() {
        if (status.capacity === undefined)
            return i18n.tr("Charge control is not running.");
        if (status.enabled === "0")
            return i18n.tr("The charge limit is turned off: the battery charges to 100 %.");
        if (!plugged)
            return i18n.tr("Not on the cable.");
        if (status.fullOnce === "1")
            return status.charging === "1" ? i18n.tr("Charging to 100 % until the cable is unplugged.")
                                            : i18n.tr("Full. Charging to 100 % until the cable is unplugged.");
        if (status.charging === "1")
            return i18n.tr("Charging to %1 %.").arg(status.limit);
        return i18n.tr("Running from the cable. The battery rests at %1 % and is not charging.")
                   .arg(status.capacity);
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

            SettingsItemTitle {
                text: i18n.tr("While the phone is on the cable")
            }

            Repeater {
                model: [
                    { key: "daily", title: i18n.tr("Everyday"),
                      text: i18n.tr("Charges to 80 % and then runs from the cable. Charging starts again below 75 %.") },
                    { key: "cable", title: i18n.tr("Mostly on the cable"),
                      text: i18n.tr("Keeps the battery at 45–55 % and runs from the cable. For long sessions with the desktop on a computer.") }
                ]

                delegate: ListItem {
                    height: layout.height + (divider.visible ? divider.height : 0)
                    objectName: "chargingMode_" + modelData.key
                    onClicked: charging.mode = modelData.key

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
                            visible: charging.mode === modelData.key
                        }
                    }
                }
            }

            SettingsItemTitle {
                text: i18n.tr("Now")
            }

            SettingsListItems.SingleValue {
                text: i18n.tr("Battery")
                value: root.status.capacity !== undefined ? root.status.capacity + " %" : ""
            }

            ListItem {
                height: statusLayout.height + (divider.visible ? divider.height : 0)
                ListItemLayout {
                    id: statusLayout
                    title.text: root.statusText()
                    title.wrapMode: Text.WordWrap
                    title.maximumLineCount: 4
                }
            }

            ListItem {
                height: fullLayout.height + (divider.visible ? divider.height : 0)
                ListItemLayout {
                    id: fullLayout
                    title.text: root.status.fullOnce === "1"
                                ? i18n.tr("Charging to 100 % once")
                                : i18n.tr("Need a full battery?")
                    subtitle.text: root.status.fullOnce === "1"
                                   ? i18n.tr("Back to the mode above when the cable is unplugged.")
                                   : i18n.tr("Charge to 100 % now. The mode above applies again after the cable is unplugged.")
                    subtitle.wrapMode: Text.WordWrap
                    subtitle.maximumLineCount: 4

                    Button {
                        SlotsLayout.position: SlotsLayout.Trailing
                        objectName: "fullOnceButton"
                        text: root.status.fullOnce === "1" ? i18n.tr("Stop") : i18n.tr("Charge to 100 %")
                        color: root.status.fullOnce === "1" ? theme.palette.normal.base
                                                            : theme.palette.normal.positive
                        onClicked: charging.fullOnce = root.status.fullOnce === "1"
                                   ? 0 : Math.floor(Date.now() / 1000)
                    }
                }
            }

            ListItem {
                height: noteLayout.height
                divider.visible: false
                ListItemLayout {
                    id: noteLayout
                    subtitle.text: i18n.tr("A battery kept below full lasts longer. At the limit the phone takes its power from the cable and the battery rests.")
                    subtitle.wrapMode: Text.WordWrap
                    subtitle.maximumLineCount: 6
                }
            }
        }
    }
}
