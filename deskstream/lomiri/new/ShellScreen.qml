/*
* Copyright (C) 2016 Canonical Ltd.
*
* This program is free software; you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation; version 3.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

import QtQuick 2.15
import Lomiri.Components 1.3
import WindowManager 1.0
import Cursor 1.1
import "Components"

ScreenWindow {
    id: screenWindow

    color: "black"
    title: "Lomiri Shell"

    property int screenIndex: -1
    // instantnoodle: a Mir virtual output (the streamed desktop, see
    // deskstream) is an extra desktop; the device's own panel keeps the
    // phone shell and stays the primary screen (greeter, fingerprint).
    readonly property bool isVirtual: screen !== null && screen.outputTypeName === "Virtual"
    readonly property bool isHandheld: deviceConfiguration.category == "phone" ||
                                       deviceConfiguration.category == "tablet"
    readonly property bool isInternal: screen !== null &&
                                       /^(Internal|LVDS|DSI|eDP|EDP)/.test(screen.outputTypeName)
    // Screens has no accessor for the other entries, so decide per screen:
    // with more than one screen the panel always stays a phone (no
    // virtual-touchpad mode) and a virtual output is always a desktop.
    readonly property string handheldScenario: deviceConfiguration.category
    readonly property bool splitPhoneDesktop: isHandheld && Screens.count > 1 &&
                                              (isVirtual || isInternal)

    // The shell has one grid unit for all its windows. On the mirserver
    // platform the UI toolkit resets it to 8 px x devicePixelRatio (1 with
    // Mir 1.8) whenever a screen is added or removed, which shrank the phone
    // UI as soon as the desktop appeared. Keep it at the panel's value
    // (scale x 8 px, e.g. 2.625 -> 21 px); deskstream renders the desktop
    // at a resolution where that still gives plenty of room.
    function panelGridUnit() {
        for (var i = 0; i < Screens.count; i++) {
            var s = Screens.get(i);
            if (s && /^(Internal|LVDS|DSI|eDP|EDP)/.test(s.outputTypeName) && s.scale > 0)
                return Math.round(s.scale * 8);
        }
        return 0;
    }
    function keepPanelGridUnit() {
        // Queued calls may land on a window that is being destroyed.
        if (typeof screenWindow.panelGridUnit !== "function")
            return;
        var gu = screenWindow.panelGridUnit();
        // While qtmir recreates the screens the panel briefly reports
        // scale 1; a phone panel never has that, so ignore it.
        if (gu > 8 && units.gridUnit !== gu)
            units.gridUnit = gu;
    }
    Component.onCompleted: Qt.callLater(keepPanelGridUnit)
    Connections {
        target: units
        function onGridUnitChanged() { Qt.callLater(screenWindow.keepPanelGridUnit); }
    }
    Connections {
        target: Screens
        function onCountChanged() { Qt.callLater(screenWindow.keepPanelGridUnit); }
    }

    readonly property bool primary: {
        // If this is the only screen then it's the primary one
        if (Screens.count === 1)
            return true;

        if (splitPhoneDesktop)
            return isInternal;

        if ((deviceConfiguration.category == "phone" || deviceConfiguration.category == "tablet")
             && Screens.count > 1 && screenIndex === 1)
            return true;

        return (Screens.count > 1 && screenIndex === 0)
    }

    DeviceConfiguration {
        id: deviceConfiguration
    }


    Loader {
        id: loader
        width: screenWindow.width
        height: screenWindow.height

        sourceComponent: {
            if (splitPhoneDesktop)
                return isVirtual ? virtualDesktopComponent : handheldShellComponent;
            if ((deviceConfiguration.category == "phone" || deviceConfiguration.category == "tablet")
                 && Screens.count > 1 && screenIndex === 0) {
                return disabledScreenComponent;
            }
            return shellComponent;
        }
    }

    Component {
        id: shellComponent
        OrientedShell {
            implicitWidth: screenWindow.width
            implicitHeight: screenWindow.height
            screen: screenWindow.screen
            visible: true
            screenIndex: screenWindow.screenIndex

            deviceConfiguration {
                overrideName: Screens.count > 1 ? "desktop" : false
            }
        }
    }

    Component {
        id: handheldShellComponent
        OrientedShell {
            implicitWidth: screenWindow.width
            implicitHeight: screenWindow.height
            screen: screenWindow.screen
            visible: true
            screenIndex: screenWindow.screenIndex
            overrideDeviceName: false
            forcedUsageScenario: screenWindow.handheldScenario
        }
    }

    Component {
        id: virtualDesktopComponent
        OrientedShell {
            implicitWidth: screenWindow.width
            implicitHeight: screenWindow.height
            screen: screenWindow.screen
            visible: true
            screenIndex: screenWindow.screenIndex
            overrideDeviceName: "desktop"
            forcedUsageScenario: "desktop"
        }
    }

    Component {
        id: disabledScreenComponent
        DisabledScreenNotice {
            screen: screenWindow.screen
            oskEnabled: Screens.count > 1
        }
    }
}
