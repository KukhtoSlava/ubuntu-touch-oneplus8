import QtQuick 2.15
import QtQuick.Window 2.15
import QtWayland.Compositor 1.15
import Deskshell 1.0

Item {
    id: root
    focus: true

    property int gu: Math.max(1, desk.gridUnit)
    property real panelHeight: 2.5 * gu
    property real dockWidth: 6 * gu
    property var frames: []
    property var focusedFrame: null
    property var starting: ({})
    property int stateRevision: 0
    // Android's windows here: DeskApi stops Android a while after the last
    // one closed (it keeps the phone awake).
    property int androidWindows: {
        stateRevision
        var n = 0
        for (var i = 0; i < frames.length; ++i) {
            var id = frames[i] ? String(frames[i].appId) : ""
            if (id === "Waydroid" || id.indexOf("waydroid.") === 0)
                n++
        }
        return n
    }
    onAndroidWindowsChanged: desk.setAndroidWindows(androidWindows)
    property int cascade: 0

    readonly property rect availableArea: Qt.rect(dockWidth, panelHeight,
                                                   Math.max(1, width - dockWidth),
                                                   Math.max(1, height - panelHeight))

    function appById(id) {
        for (var i = 0; i < desk.apps.length; ++i)
            if (desk.apps[i].appId === id) return desk.apps[i]
        return null
    }

    function copyMap(source) {
        var copy = {}
        for (var key in source) copy[key] = source[key]
        return copy
    }

    function clearStarting(appId) {
        if (!starting[appId])
            return
        delete starting[appId]
        starting = copyMap(starting)
        stateRevision++
        if (Object.keys(starting).length === 0)
            launchExpiry.stop()
    }

    function pinnedApp(id) {
        var exact = appById(id)
        if (exact) return exact
        var low = String(id).toLowerCase()
        for (var i = 0; i < desk.apps.length; ++i) {
            var aid = String(desk.apps[i].appId).toLowerCase()
            if (aid.indexOf(low + "_") === 0) return desk.apps[i]
        }
        return null
    }

    function tokenSetContains(container, subset) {
        var have = String(container || "").split(".")
        var wanted = String(subset || "").split(".")
        if (!wanted.length)
            return false
        for (var i = 0; i < wanted.length; ++i)
            if (!wanted[i] || have.indexOf(wanted[i]) < 0)
                return false
        return true
    }

    function launchedApp(shellSurface) {
        var surface = shellSurface ? shellSurface.surface : null
        var client = surface ? surface.client : null
        var pid = client ? client.processId : 0
        if (!pid)
            return null
        var launchedId = desk.appIdForPid(pid)
        return launchedId ? appById(launchedId) : null
    }

    function matchApp(shellSurface, clientId, title) {
        // A PID recorded by DeskApi is authoritative. App ids exposed by xdg-shell
        // are not the click package ids used by the application database.
        var launched = launchedApp(shellSurface)
        if (launched)
            return launched
        var cid = String(clientId || "").toLowerCase()
        var ttl = String(title || "").toLowerCase()
        var i
        for (i = 0; i < desk.apps.length; ++i)
            if (String(desk.apps[i].appId).toLowerCase() === cid) return desk.apps[i]
        for (i = 0; i < desk.apps.length; ++i) {
            var aid = String(desk.apps[i].appId).toLowerCase()
            var packageId = aid.split("_")[0]
            var base = aid.replace(/_[0-9][0-9.]*$/, "")
            if (cid && (base === cid || aid.indexOf(cid + "_") === 0 ||
                        cid.indexOf(base + "_") === 0 || packageId === cid ||
                        tokenSetContains(cid, packageId)))
                return desk.apps[i]
        }
        for (i = 0; i < desk.apps.length; ++i) {
            var name = String(desk.apps[i].name || "").toLowerCase()
            if (ttl && name && (ttl.indexOf(name) >= 0 || name.indexOf(ttl) >= 0))
                return desk.apps[i]
        }
        return null
    }

    function frameForToplevel(toplevel) {
        for (var i = 0; i < frames.length; ++i)
            if (frames[i] && frames[i].toplevel === toplevel)
                return frames[i]
        return null
    }

    function updateTransient(frame) {
        if (!frame || !frame.toplevel)
            return null
        var parentFrame = frameForToplevel(frame.toplevel.parentToplevel)
        frame.transientParent = parentFrame
        if (parentFrame) {
            frame.appId = parentFrame.appId
            frame.appName = parentFrame.appName
            frame.appIcon = parentFrame.appIcon
            if (frame.z <= parentFrame.z)
                frame.z = ++cascade + 10
        }
        return parentFrame
    }

    function topTransientFor(frame) {
        var best = frame
        while (true) {
            var next = null
            for (var i = 0; i < frames.length; ++i) {
                var candidate = frames[i]
                if (candidate && !candidate.minimized && candidate.transientParent === best &&
                        (!next || candidate.z > next.z))
                    next = candidate
            }
            if (!next)
                return best
            best = next
        }
    }

    function liveFrames(appId) {
        var result = []
        for (var i = 0; i < frames.length; ++i)
            if (frames[i] && frames[i].appId === appId) result.push(frames[i])
        return result
    }

    function dockEntries() {
        stateRevision
        var wanted = ["lomiri-system-settings", "morph-browser", "lomiri-messaging-app",
                      "lomiri-dialer-app"]
        var terminals = []
        var fileManagers = []
        var pinned = []
        var i, j, app
        for (i = 0; i < desk.apps.length; ++i) {
            app = desk.apps[i]
            var low = String(app.appId).toLowerCase()
            if (low.indexOf("terminal") >= 0)
                terminals.push(app.appId)
            else if (low.indexOf("filemanager") >= 0 || low.indexOf("file-manager") >= 0)
                fileManagers.push(app.appId)
        }
        wanted = wanted.concat(terminals, fileManagers)
        for (j = 0; j < wanted.length; ++j) {
            app = pinnedApp(wanted[j])
            if (app && pinned.indexOf(app.appId) < 0) pinned.push(app.appId)
        }
        for (i = 0; i < frames.length; ++i)
            if (frames[i] && pinned.indexOf(frames[i].appId) < 0) pinned.push(frames[i].appId)
        var out = []
        for (i = 0; i < pinned.length; ++i) {
            app = appById(pinned[i])
            var wins = liveFrames(pinned[i])
            if (!app && wins.length)
                app = { appId: pinned[i], name: wins[0].appName, icon: "" }
            if (!app) continue
            out.push({ appId: app.appId, name: app.name, icon: app.icon || "",
                       running: wins.length > 0,
                       focused: focusedFrame && focusedFrame.appId === app.appId && !focusedFrame.minimized,
                       starting: !!starting[app.appId] })
        }
        return out
    }

    function raiseFrame(frame) {
        if (!frame || frames.indexOf(frame) < 0)
            return
        frame = topTransientFor(frame)
        if (frame.transientParent)
            frame.transientParent.minimized = false
        if (focusedFrame && focusedFrame !== frame)
            focusedFrame.focused = false
        frame.minimized = false
        frame.focused = true
        frame.z = ++cascade + 10
        focusedFrame = frame
        frame.surfaceItem.forceActiveFocus()
        // Wayland keyboard focus too, not only the QML item's.
        frame.surfaceItem.takeFocus()
        frame.surfaceItem.setPrimary()
        stateRevision++
    }

    function refreshFrameIdentity(frame) {
        if (!frame || frames.indexOf(frame) < 0 || !frame.toplevel)
            return
        var parentFrame = updateTransient(frame)
        var app = parentFrame ? { appId: parentFrame.appId, name: parentFrame.appName,
                                  icon: parentFrame.appIcon } :
                                matchApp(frame.shellSurface, frame.toplevel.appId, frame.toplevel.title)
        if (app) {
            frame.appId = app.appId
            frame.appName = app.name
            frame.appIcon = app.icon || ""
            if (starting[app.appId]) {
                clearStarting(app.appId)
            }
        } else if (frame.toplevel.appId) {
            frame.appId = frame.toplevel.appId
            frame.appName = frame.toplevel.title || frame.toplevel.appId
        }
        for (var i = 0; i < frames.length; ++i) {
            var child = frames[i]
            if (child && child !== frame && child.transientParent === frame) {
                child.appId = frame.appId
                child.appName = frame.appName
                child.appIcon = frame.appIcon
            }
        }
        stateRevision++
    }

    function minimizeFrame(frame) {
        if (!frame) return
        frame.minimized = true
        frame.focused = false
        if (focusedFrame === frame) focusedFrame = null
        focusTopmost()
        stateRevision++
        if (!focusedFrame) root.forceActiveFocus()
    }

    function focusTopmost() {
        var best = null
        for (var i = 0; i < frames.length; ++i)
            if (frames[i] && !frames[i].minimized && (!best || frames[i].z > best.z)) best = frames[i]
        if (best) raiseFrame(best)
    }

    function removeFrame(frame) {
        var index = frames.indexOf(frame)
        if (index < 0) return
        var wasFocused = focusedFrame === frame
        frames.splice(index, 1)
        frames = frames.slice(0)
        if (wasFocused) focusedFrame = null
        stateRevision++
        if (wasFocused) focusTopmost()
        frame.destroy()
    }

    function activateApp(appId) {
        if (starting[appId])
            return
        var wins = liveFrames(appId)
        if (wins.length) {
            var target = wins[0]
            for (var i = 1; i < wins.length; ++i)
                if (wins[i].z > target.z) target = wins[i]
            if (focusedFrame === target && !target.minimized)
                minimizeFrame(target)
            else
                raiseFrame(target)
            return
        }
        if (desk.singleInstanceOnPhone(appId)) {
            phoneDialog.ask(appId)
            return
        }
        // Android shows one window at a time: with its whole UI open, an
        // Android app opens in there, no new window comes.
        var app = appById(appId)
        if (app && app.android && app.androidPackage) {
            var android = liveFrames("Waydroid")
            if (android.length) {
                desk.launch(appId)
                raiseFrame(android[0])
                return
            }
        }
        if (desk.launch(appId)) {
            starting[appId] = Date.now() + desk.launchTimeout(appId)
            starting = copyMap(starting)
            stateRevision++
            launchExpiry.start()
        }
    }

    function createFrame(shellSurface, toplevel) {
        console.log("deskshell: window " + (toplevel ? toplevel.appId : "wl_shell") + " at " + Date.now())
        var app = matchApp(shellSurface, toplevel ? toplevel.appId : "", toplevel ? toplevel.title : "")
        var aid = app ? app.appId : (toplevel && toplevel.appId ? toplevel.appId : "wl-shell-" + (frames.length + 1))
        var aw = availableArea.width
        var ah = availableArea.height
        var cw = Math.max(30 * gu, Math.round(aw * 0.60))
        var ch = Math.max(24 * gu, Math.round(ah * 0.75))
        var minClientW = 1
        var minClientH = 1
        if (toplevel && toplevel.minSize) {
            if (toplevel.minSize.width > 0) minClientW = toplevel.minSize.width
            if (toplevel.minSize.height > 0) minClientH = toplevel.minSize.height
            cw = Math.max(cw, minClientW + 0.3 * gu)
            ch = Math.max(ch, minClientH + 3.35 * gu)
        }
        if (toplevel && toplevel.maxSize) {
            if (toplevel.maxSize.width > 0)
                cw = Math.max(minClientW + 0.3 * gu, Math.min(cw, toplevel.maxSize.width + 0.3 * gu))
            if (toplevel.maxSize.height > 0)
                ch = Math.max(minClientH + 3.35 * gu, Math.min(ch, toplevel.maxSize.height + 3.35 * gu))
        }
        cw = Math.min(cw, aw)
        ch = Math.min(ch, ah)
        var offset = (frames.length % 8) * 2.2 * gu
        var frame = frameComponent.createObject(windowLayer, {
            gu: gu, shellSurface: shellSurface, toplevel: toplevel,
            appId: aid, appName: app ? app.name : (toplevel && toplevel.title ? toplevel.title : "Application"),
            appIcon: app && app.icon ? app.icon : "",
            availableArea: availableArea,
            x: Math.min(availableArea.x + 3 * gu + offset, availableArea.x + aw - cw),
            y: Math.min(availableArea.y + 2 * gu + offset, availableArea.y + ah - ch),
            width: cw, height: ch
        })
        if (!frame) return
        frame.activated.connect(raiseFrame)
        frame.minimizeRequested.connect(minimizeFrame)
        frame.frameDestroyed.connect(removeFrame)
        frame.identityChanged.connect(refreshFrameIdentity)
        frames.push(frame)
        frames = frames.slice(0)
        var parentFrame = updateTransient(frame)
        if (parentFrame) {
            frame.x = Math.max(availableArea.x,
                               Math.min(parentFrame.x + (parentFrame.width - frame.width) / 2,
                                        availableArea.x + availableArea.width - frame.width))
            frame.y = Math.max(availableArea.y,
                               Math.min(parentFrame.y + (parentFrame.height - frame.height) / 2,
                                        availableArea.y + availableArea.height - frame.height))
        }
        if (starting[aid]) {
            clearStarting(aid)
        }
        stateRevision++
        if (toplevel) frame.configureNormal(cw, ch, false)
        raiseFrame(frame)
    }

    function focusPopupParent(popup) {
        if (!popup || !popup.parentXdgSurface)
            return
        for (var i = 0; i < frames.length; ++i) {
            var frame = frames[i]
            if (frame && frame.toplevel && frame.toplevel.xdgSurface === popup.parentXdgSurface) {
                raiseFrame(frame)
                return
            }
        }
    }

    function cycleWindows() {
        var ordered = []
        for (var i = 0; i < frames.length; ++i)
            if (frames[i] && !frames[i].transientParent) ordered.push(frames[i])
        if (!ordered.length) return
        ordered.sort(function(a, b) { return b.z - a.z })
        var current = focusedFrame
        while (current && current.transientParent)
            current = current.transientParent
        var index = ordered.indexOf(current)
        raiseFrame(ordered[(index + 1) % ordered.length])
    }

    function toggleMenu() {
        if (appMenu.visible) {
            appMenu.close()
        } else {
            appMenu.open()
        }
    }

    function toggleSystemMonitor() {
        systemMonitor.visible = !systemMonitor.visible
    }

    Rectangle {
        anchors.fill: parent
        color: "#5E2750"
        gradient: Gradient {
            GradientStop { position: 0; color: "#5E2750" }
            GradientStop { position: 1; color: "#2c1428" }
        }
    }

    Item { id: windowLayer; anchors.fill: parent }

    // content-hub peers asked for by an app here (DeskApi moves them from
    // the phone's screen): open or raise them on the desktop.
    Connections {
        target: desk
        function onLaunchRequested(appId) {
            var wins = root.liveFrames(appId)
            if (wins.length) root.raiseFrame(wins[0])
            else root.activateApp(appId)
        }
    }

    // A single-instance app already open on the phone: a second copy would
    // only hand over to it (on the phone's screen), so ask what to do.
    Rectangle {
        id: phoneDialog
        objectName: "phoneDialog"
        property string appId: ""
        function ask(id) { appId = id; visible = true; forceActiveFocus() }
        function done(move) {
            visible = false
            if (root.focusedFrame && root.focusedFrame.surfaceItem)
                root.focusedFrame.surfaceItem.forceActiveFocus()
            else
                root.forceActiveFocus()
            if (move) {
                desk.moveFromPhone(appId)
                root.starting[appId] = Date.now() + desk.launchTimeout(appId)
                root.starting = root.copyMap(root.starting)
                root.stateRevision++
                launchExpiry.start()
            }
        }
        visible: false
        z: 3000
        anchors.fill: parent
        color: "#66000000"
        MouseArea { anchors.fill: parent; onClicked: phoneDialog.done(false) }
        Rectangle {
            anchors.centerIn: parent
            width: 46 * root.gu
            height: dialogColumn.height + 4 * root.gu
            radius: 0.8 * root.gu
            color: "#f7f7f7"
            MouseArea { anchors.fill: parent } // keep clicks inside
            Column {
                id: dialogColumn
                x: 2 * root.gu; y: 2 * root.gu
                width: parent.width - 4 * root.gu
                spacing: 1.5 * root.gu
                Text {
                    width: parent.width
                    wrapMode: Text.Wrap
                    font.family: "Ubuntu"; font.pixelSize: 1.8 * root.gu; color: "#111"
                    text: {
                        var a = root.appInfo(phoneDialog.appId)
                        return qsTr("%1 is open on the phone").arg(a ? a.name : phoneDialog.appId)
                    }
                }
                Text {
                    width: parent.width
                    wrapMode: Text.Wrap
                    font.family: "Ubuntu"; font.pixelSize: 1.4 * root.gu; color: "#444"
                    text: qsTr("It can run in one place at a time. Move it here? It closes on the phone (unsaved changes there may be lost).")
                }
                Row {
                    anchors.right: parent.right
                    spacing: 1 * root.gu
                    Repeater {
                        model: [ { name: "phoneDialogCancel", text: qsTr("Cancel"), move: false },
                                 { name: "phoneDialogMove", text: qsTr("Move here"), move: true } ]
                        Rectangle {
                            objectName: modelData.name
                            width: label.implicitWidth + 3 * root.gu
                            height: 3.6 * root.gu
                            radius: 0.5 * root.gu
                            color: modelData.move ? (btn.pressed ? "#c7461b" : "#E95420")
                                                  : (btn.pressed ? "#cdcdcd" : "#e4e4e4")
                            Text {
                                id: label
                                anchors.centerIn: parent
                                text: modelData.text
                                font.family: "Ubuntu"; font.pixelSize: 1.4 * root.gu
                                color: modelData.move ? "white" : "#111"
                            }
                            MouseArea { id: btn; anchors.fill: parent; onClicked: phoneDialog.done(modelData.move) }
                        }
                    }
                }
            }
        }
        // Modal: keys stay here (Escape cancels), not in the app behind.
        Keys.onPressed: function(event) {
            event.accepted = true
            if (event.key === Qt.Key_Escape) done(false)
        }
        Keys.onReleased: function(event) { event.accepted = true }
    }

    // Splash for apps on their way (like Lomiri's on the phone): right away
    // where the window will open, until the app shows its first window.
    function appInfo(appId) {
        var list = desk.apps
        for (var i = 0; i < list.length; ++i)
            if (list[i].appId === appId) return list[i]
        return null
    }
    Repeater {
        model: Object.keys(root.starting)
        delegate: Rectangle {
            readonly property var info: root.appInfo(modelData)
            readonly property real offset: (root.frames.length % 8) * 2.2 * root.gu
            z: root.cascade + 11
            x: root.availableArea.x + 3 * root.gu + offset + index * 2.2 * root.gu
            y: root.availableArea.y + 2 * root.gu + offset + index * 2.2 * root.gu
            width: Math.round(root.availableArea.width * 0.60)
            height: Math.round(root.availableArea.height * 0.75)
            color: "#f4f4f4"
            border.color: "#E95420"
            Rectangle {
                width: parent.width; height: 3.2 * root.gu
                color: "#5E2750"
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    x: 9 * root.gu
                    text: parent.parent.info ? parent.parent.info.name : modelData
                    color: "white"; font.family: "Ubuntu"; font.pixelSize: 1.4 * root.gu
                }
            }
            Image {
                id: splashIcon
                anchors.centerIn: parent
                width: 8 * root.gu; height: width
                sourceSize: Qt.size(width, height)
                source: parent.info && parent.info.icon ? parent.info.icon : ""
                // A gentle pulse while it loads (redraws only while shown).
                SequentialAnimation on opacity {
                    running: !!root.starting[modelData]
                    loops: Animation.Infinite
                    NumberAnimation { from: 1.0; to: 0.45; duration: 600 }
                    NumberAnimation { from: 0.45; to: 1.0; duration: 600 }
                }
            }
        }
    }

    Dock {
        id: dock
        z: 1000
        x: 0
        y: root.panelHeight
        width: root.dockWidth
        height: root.height - root.panelHeight
        gu: root.gu
        entries: root.dockEntries()
        onAppClicked: root.activateApp(appId)
        onMenuRequested: root.toggleMenu()
    }

    Panel {
        id: panel
        z: 1001
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: root.panelHeight
        gu: root.gu
        battery: desk.battery
        charging: desk.charging
        onMenuRequested: root.toggleMenu()
        onSystemMonitorRequested: root.toggleSystemMonitor()
    }

    SystemMonitor {
        id: systemMonitor
        z: 1500
        // Its own scale: readable on a 1080p desktop seen in a browser.
        gu: Math.round(root.gu * 1.7)
        availableArea: root.availableArea
        onCloseRequested: visible = false
    }

    AppMenu {
        id: appMenu
        z: 2000
        anchors.fill: parent
        gu: root.gu
        apps: desk.apps
        onLaunchRequested: root.activateApp(appId)
        onCloseRequested: {
            if (root.focusedFrame && !root.focusedFrame.minimized)
                root.focusedFrame.surfaceItem.forceActiveFocus()
            else
                root.forceActiveFocus()
        }
    }

    Connections {
        target: desk
        function onLaunchEnded(appId) { root.clearStarting(appId) }
    }

    Timer {
        id: launchExpiry
        interval: 1000
        repeat: true
        onTriggered: {
            var changed = false
            var active = false
            var now = Date.now()
            for (var key in root.starting) {
                if (root.starting[key] <= now) {
                    delete root.starting[key]
                    changed = true
                } else {
                    active = true
                }
            }
            if (changed) {
                root.starting = root.copyMap(root.starting)
                root.stateRevision++
            }
            if (!active) stop()
        }
    }

    // Shell shortcuts come from C++ (main.cpp): the off-screen window is
    // never "active", so QML Shortcut items would not fire.
    function closeFocused() {
        if (root.focusedFrame && root.focusedFrame.toplevel)
            root.focusedFrame.toplevel.sendClose()
    }

    Component {
        id: frameComponent
        WindowFrame {}
    }

    DeskCompositor {
        id: compositor
        socketName: desk.socketName
        // DeskCompositor reads one text offer with size and time limits.
        retainedSelection: false

        WaylandOutput {
            compositor: compositor
            window: deskWindow
            sizeFollowsWindow: true
        }
        XdgShell {
            onToplevelCreated: function(toplevel, xdgSurface) {
                root.createFrame(xdgSurface, toplevel)
            }
            onPopupCreated: function(popup, xdgSurface) {
                // ShellSurfaceItem creates and positions the popup item. Bring its
                // owning frame to the front and give that client keyboard focus.
                root.focusPopupParent(popup)
            }
        }
        WlShell {
            onWlShellSurfaceCreated: function(shellSurface) {
                root.createFrame(shellSurface, null)
            }
        }
        XdgDecorationManagerV1 {
            preferredMode: XdgToplevel.ServerSideDecoration
        }
        QtWindowManager {}
    }

    onAvailableAreaChanged: {
        for (var i = 0; i < frames.length; ++i) {
            var f = frames[i]
            if (!f) continue
            f.availableArea = availableArea
            if (f.maximized) {
                f.x = availableArea.x; f.y = availableArea.y
                f.width = availableArea.width; f.height = availableArea.height
                if (f.toplevel) f.toplevel.sendMaximized(f.clientSizeFor(f.width, f.height))
            } else {
                var oldWidth = f.width
                var oldHeight = f.height
                f.width = Math.min(f.width, availableArea.width)
                f.height = Math.min(f.height, availableArea.height)
                f.x = Math.max(availableArea.x, Math.min(f.x, availableArea.x + availableArea.width - f.width))
                f.y = Math.max(availableArea.y, Math.min(f.y, availableArea.y + availableArea.height - f.titleHeight))
                if (f.toplevel && (f.width !== oldWidth || f.height !== oldHeight))
                    f.configureNormal(f.width, f.height, false)
            }
        }
    }
}
