import QtQuick 2.15
import QtWayland.Compositor 1.15

Item {
    id: frame
    property int gu: 10
    property var shellSurface: null
    property var toplevel: null
    property string appId: ""
    property string appIcon: ""
    property string appName: "Application"
    objectName: "frame" // test bench: window list (main.cpp stateIfRequested)
    readonly property bool hasContent: !!(surfaceView.surface && surfaceView.surface.hasContent)
    property var transientParent: null
    property bool focused: false
    property bool minimized: false
    property bool maximized: false
    property rect availableArea: Qt.rect(0, 0, 800, 600)
    property alias surfaceItem: surfaceView
    property real borderSize: Math.max(1, Math.round(0.15 * gu))
    property real titleHeight: 3.2 * gu
    property rect restoreGeometry: Qt.rect(0, 0, 640, 480)
    property point dragOrigin: Qt.point(0, 0)
    property rect dragGeometry: Qt.rect(0, 0, 0, 0)
    property int resizeEdges: 0
    property int lastConfiguredWidth: -1
    property int lastConfiguredHeight: -1
    property bool lastConfigureWasResize: false

    signal activated(var frame)
    signal minimizeRequested(var frame)
    signal frameDestroyed(var frame)
    signal identityChanged(var frame)

    visible: !minimized

    function safeTitle() {
        var title = toplevel ? String(toplevel.title || "").trim() : ""
        var clientId = toplevel ? String(toplevel.appId || "").trim() : ""
        // Apps that never set a title get their id as one
        // ("filemanager.ubports"): show the app's name instead.
        var looksLikeId = /^[A-Za-z0-9_.-]+$/.test(title) && title.indexOf(".") >= 0
        var pkg = String(appId || "").split("_")[0].toLowerCase()
        if (title && title.toLowerCase() !== clientId.toLowerCase() && !looksLikeId &&
                title.toLowerCase() !== pkg)
            return title
        return appName || "Application"
    }

    function activate() {
        if (!shellSurface)
            return
        activated(frame)
        surfaceView.forceActiveFocus()
        surfaceView.setPrimary()
    }

    function clientSizeFor(w, h) {
        var cw = Math.max(1, Math.round(w - 2 * borderSize))
        var ch = Math.max(1, Math.round(h - titleHeight - borderSize))
        if (toplevel) {
            var mn = toplevel.minSize
            var mx = toplevel.maxSize
            if (mn && mn.width > 0) cw = Math.max(cw, mn.width)
            if (mn && mn.height > 0) ch = Math.max(ch, mn.height)
            if (mx && mx.width > 0) cw = Math.min(cw, mx.width)
            if (mx && mx.height > 0) ch = Math.min(ch, mx.height)
        }
        return Qt.size(cw, ch)
    }

    function configureNormal(w, h, resizing) {
        if (!toplevel)
            return
        var size = clientSizeFor(w, h)
        if (size.width === lastConfiguredWidth && size.height === lastConfiguredHeight &&
                resizing === lastConfigureWasResize)
            return
        lastConfiguredWidth = size.width
        lastConfiguredHeight = size.height
        lastConfigureWasResize = resizing
        if (resizing)
            toplevel.sendResizing(size)
        else
            toplevel.sendUnmaximized(size)
    }

    function minimumOuterSize() {
        var w = 18 * gu
        var h = 12 * gu
        if (toplevel && toplevel.minSize) {
            if (toplevel.minSize.width > 0) w = Math.max(w, toplevel.minSize.width + 2 * borderSize)
            if (toplevel.minSize.height > 0) h = Math.max(h, toplevel.minSize.height + titleHeight + borderSize)
        }
        return Qt.size(w, h)
    }

    function maximumOuterSize() {
        var w = availableArea.width
        var h = availableArea.height
        if (toplevel && toplevel.maxSize) {
            if (toplevel.maxSize.width > 0) w = Math.min(w, toplevel.maxSize.width + 2 * borderSize)
            if (toplevel.maxSize.height > 0) h = Math.min(h, toplevel.maxSize.height + titleHeight + borderSize)
        }
        return Qt.size(w, h)
    }

    function toggleMaximized() {
        if (!toplevel)
            return
        if (maximized) {
            maximized = false
            width = Math.min(restoreGeometry.width, availableArea.width)
            height = Math.min(restoreGeometry.height, availableArea.height)
            x = Math.max(availableArea.x,
                         Math.min(restoreGeometry.x, availableArea.x + availableArea.width - width))
            y = Math.max(availableArea.y,
                         Math.min(restoreGeometry.y, availableArea.y + availableArea.height - height))
            toplevel.sendUnmaximized(clientSizeFor(width, height))
        } else {
            restoreGeometry = Qt.rect(x, y, width, height)
            maximized = true
            x = availableArea.x
            y = availableArea.y
            width = availableArea.width
            height = availableArea.height
            toplevel.sendMaximized(clientSizeFor(width, height))
        }
    }

    function beginResize(edges, mouseArea, mouse) {
        if (maximized)
            return
        activate()
        resizeEdges = edges
        dragOrigin = mouseArea.mapToItem(null, mouse.x, mouse.y)
        dragGeometry = Qt.rect(x, y, width, height)
    }

    function updateResize(mouseArea, mouse) {
        if (!resizeEdges || maximized)
            return
        var p = mouseArea.mapToItem(null, mouse.x, mouse.y)
        var dx = p.x - dragOrigin.x
        var dy = p.y - dragOrigin.y
        var nx = dragGeometry.x
        var ny = dragGeometry.y
        var nw = dragGeometry.width
        var nh = dragGeometry.height
        if (resizeEdges & Qt.LeftEdge) { nx += dx; nw -= dx }
        if (resizeEdges & Qt.RightEdge) nw += dx
        if (resizeEdges & Qt.TopEdge) { ny += dy; nh -= dy }
        if (resizeEdges & Qt.BottomEdge) nh += dy
        var min = minimumOuterSize()
        var max = maximumOuterSize()
        var minW = Math.min(min.width, availableArea.width)
        var minH = Math.min(min.height, availableArea.height)
        if (nw < minW) { if (resizeEdges & Qt.LeftEdge) nx -= minW - nw; nw = minW }
        if (nh < minH) { if (resizeEdges & Qt.TopEdge) ny -= minH - nh; nh = minH }
        if (nw > max.width) { if (resizeEdges & Qt.LeftEdge) nx += nw - max.width; nw = max.width }
        if (nh > max.height) { if (resizeEdges & Qt.TopEdge) ny += nh - max.height; nh = max.height }
        nx = Math.max(availableArea.x, nx)
        ny = Math.max(availableArea.y, ny)
        nw = Math.min(nw, availableArea.x + availableArea.width - nx)
        nh = Math.min(nh, availableArea.y + availableArea.height - ny)
        x = nx; y = ny; width = nw; height = nh
        configureNormal(width, height, true)
    }

    function endResize() {
        if (resizeEdges)
            configureNormal(width, height, false)
        resizeEdges = 0
    }

    Rectangle {
        anchors.fill: parent
        color: "#f4f4f4"
        border.color: frame.focused ? "#E95420" : "#6b5968"
        border.width: frame.borderSize
    }

    Rectangle {
        id: titleBar
        x: frame.borderSize
        y: frame.borderSize
        width: parent.width - 2 * frame.borderSize
        height: frame.titleHeight - frame.borderSize
        color: frame.focused ? "#5E2750" : "#6b5968"

        Row {
            z: 2
            anchors.left: parent.left
            anchors.leftMargin: 0.8 * frame.gu
            anchors.verticalCenter: parent.verticalCenter
            spacing: 0.65 * frame.gu

            Repeater {
                model: ["close", "minimize", "maximize"]
                Rectangle {
                    width: 1.65 * frame.gu
                    height: width
                    radius: width / 2
                    color: modelData === "close" ? "#E95420" : "#dedede"
                    border.color: "#44000000"
                    border.width: 1
                    Text {
                        anchors.centerIn: parent
                        text: modelData === "close" ? "×" : (modelData === "minimize" ? "−" : "□")
                        color: modelData === "close" ? "white" : "#3a3038"
                        font.family: "Ubuntu"
                        font.pixelSize: 1.05 * frame.gu
                    }
                    MouseArea {
                        anchors.fill: parent
                        onPressed: mouse.accepted = true
                        onClicked: {
                            if (modelData === "close") {
                                if (frame.toplevel) frame.toplevel.sendClose()
                            } else if (modelData === "minimize") {
                                frame.minimizeRequested(frame)
                            } else {
                                frame.toggleMaximized()
                            }
                        }
                    }
                }
            }
        }

        Text {
            z: 1
            anchors.left: parent.left
            anchors.leftMargin: 8 * frame.gu
            anchors.right: parent.right
            anchors.rightMargin: 1 * frame.gu
            anchors.verticalCenter: parent.verticalCenter
            text: frame.safeTitle()
            color: "white"
            elide: Text.ElideRight
            font.family: "Ubuntu"
            font.pixelSize: 1.25 * frame.gu
        }

        MouseArea {
            id: titleDrag
            anchors.fill: parent
            anchors.leftMargin: 7 * frame.gu
            property point startPoint
            property point startWindow
            onPressed: {
                frame.activate()
                startPoint = mapToItem(null, mouse.x, mouse.y)
                startWindow = Qt.point(frame.x, frame.y)
            }
            onPositionChanged: {
                if (!pressed || frame.maximized) return
                var p = mapToItem(null, mouse.x, mouse.y)
                frame.x = Math.max(frame.availableArea.x,
                                   Math.min(frame.availableArea.x + frame.availableArea.width - frame.width,
                                            startWindow.x + p.x - startPoint.x))
                frame.y = Math.max(frame.availableArea.y,
                                   Math.min(frame.availableArea.y + frame.availableArea.height - frame.titleHeight,
                                            startWindow.y + p.y - startPoint.y))
            }
            onDoubleClicked: frame.toggleMaximized()
        }
    }

    // Until the app draws its first frame: its icon, not an empty hole.
    Image {
        anchors.centerIn: surfaceView
        width: 8 * frame.gu; height: width
        sourceSize: Qt.size(width, height)
        visible: !(surfaceView.surface && surfaceView.surface.hasContent)
        source: frame.appIcon
    }

    ShellSurfaceItem {
        id: surfaceView
        x: frame.borderSize
        y: frame.titleHeight
        width: Math.max(1, frame.width - 2 * frame.borderSize)
        height: Math.max(1, frame.height - frame.titleHeight - frame.borderSize)
        shellSurface: frame.shellSurface
        moveItem: frame
        autoCreatePopupItems: true
        focusOnClick: true
        onSurfaceDestroyed: frame.frameDestroyed(frame)
        onActiveFocusChanged: if (activeFocus) frame.activated(frame)
        Connections {
            target: surfaceView.surface
            ignoreUnknownSignals: true
            function onHasContentChanged() {
                if (surfaceView.surface && surfaceView.surface.hasContent)
                    console.log("deskshell: first content " + frame.appId + " at " + Date.now())
            }
        }
    }

    Connections {
        target: frame.toplevel
        ignoreUnknownSignals: true
        function onAppIdChanged() { frame.identityChanged(frame) }
        function onTitleChanged() { frame.identityChanged(frame) }
        function onParentToplevelChanged() { frame.identityChanged(frame) }
    }

    // Eight resize targets, reaching a little outside the visible frame so a
    // mouse finds them easily; above the client surface (z), corners above
    // edges.
    readonly property real grab: Math.round(0.8 * gu)
    readonly property real edge: frame.borderSize * 2 + grab
    readonly property real corner: gu + grab
    // The model is a fixed list: a model built from the frame's size would
    // be rebuilt on every resize step, destroying the handle being dragged.
    Repeater {
        model: [Qt.LeftEdge, Qt.RightEdge, Qt.TopEdge, Qt.BottomEdge,
                Qt.LeftEdge | Qt.TopEdge, Qt.RightEdge | Qt.TopEdge,
                Qt.LeftEdge | Qt.BottomEdge, Qt.RightEdge | Qt.BottomEdge]
        MouseArea {
            readonly property int e: modelData
            readonly property bool isCorner: (e & (Qt.LeftEdge | Qt.RightEdge)) && (e & (Qt.TopEdge | Qt.BottomEdge))
            x: (e & Qt.LeftEdge) ? -frame.grab
               : (e & Qt.RightEdge) ? frame.width - (isCorner ? frame.gu : frame.borderSize * 2) : 0
            y: (e & Qt.TopEdge) ? -frame.grab
               : (e & Qt.BottomEdge) ? frame.height - (isCorner ? frame.gu : frame.borderSize * 2)
               : frame.titleHeight
            width: isCorner ? frame.corner
                   : (e & (Qt.LeftEdge | Qt.RightEdge)) ? frame.edge : frame.width
            height: isCorner ? frame.corner
                    : (e & (Qt.TopEdge | Qt.BottomEdge))
                      ? ((e & Qt.TopEdge) ? frame.grab + frame.borderSize : frame.edge)
                      : frame.height - frame.titleHeight
            z: isCorner ? 101 : 100
            cursorShape: isCorner
                ? ((e === (Qt.LeftEdge | Qt.TopEdge) || e === (Qt.RightEdge | Qt.BottomEdge))
                   ? Qt.SizeFDiagCursor : Qt.SizeBDiagCursor)
                : ((e & (Qt.LeftEdge | Qt.RightEdge)) ? Qt.SizeHorCursor : Qt.SizeVerCursor)
            enabled: !frame.maximized
            onPressed: frame.beginResize(e, this, mouse)
            onPositionChanged: if (pressed) frame.updateResize(this, mouse)
            onReleased: frame.endResize()
            onCanceled: frame.endResize()
        }
    }
}
