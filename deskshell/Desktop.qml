import QtQuick 2.15
import QtQuick.Window 2.15
import QtWayland.Compositor 1.15

Rectangle {
    id: deskRoot
    color: "#5e2750"
    Text {
        anchors.centerIn: parent
        text: "deskshell " + Qt.formatTime(new Date(), "hh:mm:ss")
        color: "white"
        font.pixelSize: 64
    }
    WaylandCompositor {
        id: comp
        socketName: desk.socketName
        WaylandOutput {
            id: out
            compositor: comp
            window: deskWindow
            sizeFollowsWindow: true
        }
        XdgShell {
            onToplevelCreated: function(toplevel, xdgSurface) {
                var item = chrome.createObject(deskRoot, { "shellSurface": xdgSurface });
                console.log("deskshell: new window", toplevel.title, toplevel.appId);
            }
        }
        WlShell {
            onWlShellSurfaceCreated: function(shellSurface) {
                chrome.createObject(deskRoot, { "shellSurface": shellSurface });
                console.log("deskshell: new wl_shell window");
            }
        }
        QtWindowManager {}
        Component {
            id: chrome
            ShellSurfaceItem {
                x: 100 + Math.random() * 400
                y: 100 + Math.random() * 200
                onSurfaceDestroyed: destroy()
            }
        }
    }
}
