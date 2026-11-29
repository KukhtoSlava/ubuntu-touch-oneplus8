/*
 * Entry for "Desktop on PC" in the System Settings overview. The settings
 * app has a fixed set of category sections (Network, Personal, System), so
 * this uncategorized entry brings its own section title.
 */

import QtQuick 2.12
import SystemSettings 1.0
import SystemSettings.ListItems 1.0 as SettingsListItems
import Lomiri.Components 1.3

Column {
    id: entry

    anchors.left: parent ? parent.left : undefined
    anchors.right: parent ? parent.right : undefined

    signal clicked()
    // Set by the overview to highlight the open page in two-column layouts.
    property color color: "transparent"

    SettingsItemTitle {
        text: i18n.tr("Phone as a computer")
    }

    SettingsListItems.IconProgression {
        objectName: "entryComponent-remote-desktop"
        text: i18n.tr(model.displayName)
        iconSource: model.icon
        color: entry.color
        onClicked: entry.clicked()
    }
}
