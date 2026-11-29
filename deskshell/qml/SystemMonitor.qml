import QtQuick 2.15

Item {
    id: monitor
    objectName: "systemMonitor"
    property int gu: 10
    property rect availableArea: Qt.rect(0, 0, 800, 600)
    property bool placed: false

    width: 26 * gu
    height: 40 * gu
    visible: false
    focus: false

    signal closeRequested()

    function placeInitially() {
        if (placed || !parent)
            return
        x = Math.max(availableArea.x, availableArea.x + availableArea.width - width - gu)
        y = availableArea.y + gu
        placed = true
    }

    // sysmon.history is converted from C++ on every read: take it once per
    // sample (onUpdated below), not once per graph and point.
    property var hist: ({})
    function sample(series) {
        return hist[series] ? hist[series] : []
    }

    function valueAt(values, index) {
        return values && index < values.length ? Number(values[index]) : -1
    }

    function percent(value) {
        return Number(value) < 0 ? "—" : Math.round(Number(value)) + "%"
    }

    function mhz(value) {
        return Number(value) < 0 ? "—" : Math.round(Number(value)) + " MHz"
    }

    function gib(value) {
        return Number(value) < 0 ? "—" : (Number(value) / 1024).toFixed(1) + " GB"
    }

    function rate(value) {
        value = Number(value)
        if (value < 0)
            return "—"
        return value >= 1024 ? (value / 1024).toFixed(value >= 10240 ? 0 : 1) + " MiB/s"
                             : value.toFixed(value >= 100 ? 0 : 1) + " KiB/s"
    }

    function temperature(value) {
        return Number(value) < 0 ? "—" : Math.round(Number(value)) + "°C"
    }

    function temperatureColor(value) {
        value = Number(value)
        return value > 75 ? "#ef5350" : (value > 60 ? "#E95420" : "#eeeeee")
    }

    function graphGrid(ctx, canvas) {
        ctx.strokeStyle = "#20ffffff"
        ctx.lineWidth = 1
        for (var i = 1; i < 4; ++i) {
            var y = Math.round(i * canvas.height / 4) + 0.5
            ctx.beginPath()
            ctx.moveTo(0, y)
            ctx.lineTo(canvas.width, y)
            ctx.stroke()
        }
    }

    function drawSeries(ctx, canvas, values, maximum, color, fillColor) {
        if (!values || !values.length || maximum <= 0)
            return
        var points = []
        var slots = Math.max(2, sysmon.historyLength)
        var firstX = canvas.width * (slots - values.length) / (slots - 1)
        for (var i = 0; i < values.length; ++i) {
            var value = Number(values[i])
            if (value < 0 || isNaN(value))
                continue
            points.push({ x: firstX + canvas.width * i / (slots - 1),
                          y: canvas.height - Math.min(maximum, value) * canvas.height / maximum })
        }
        if (!points.length)
            return
        if (fillColor) {
            ctx.fillStyle = fillColor
            ctx.beginPath()
            ctx.moveTo(points[0].x, canvas.height)
            for (i = 0; i < points.length; ++i)
                ctx.lineTo(points[i].x, points[i].y)
            ctx.lineTo(points[points.length - 1].x, canvas.height)
            ctx.closePath()
            ctx.fill()
        }
        ctx.strokeStyle = color
        ctx.lineWidth = 1.4
        ctx.beginPath()
        ctx.moveTo(points[0].x, points[0].y)
        for (i = 1; i < points.length; ++i)
            ctx.lineTo(points[i].x, points[i].y)
        ctx.stroke()
    }

    function paintPercent(canvas, series, color, fill) {
        var ctx = canvas.getContext("2d")
        ctx.reset()
        graphGrid(ctx, canvas)
        drawSeries(ctx, canvas, sample(series), 100, color, fill)
    }

    function paintNetwork(canvas) {
        var ctx = canvas.getContext("2d")
        ctx.reset()
        graphGrid(ctx, canvas)
        var rx = sample("netRx")
        var tx = sample("netTx")
        var maximum = 1
        var i
        for (i = 0; i < rx.length; ++i)
            if (Number(rx[i]) >= 0) maximum = Math.max(maximum, Number(rx[i]))
        for (i = 0; i < tx.length; ++i)
            if (Number(tx[i]) >= 0) maximum = Math.max(maximum, Number(tx[i]))
        maximum *= 1.1
        drawSeries(ctx, canvas, rx, maximum, "#62c5ff", "#1862c5ff")
        drawSeries(ctx, canvas, tx, maximum, "#E95420", "#14E95420")
    }

    // Placed when first shown (the desktop's size is known by then).
    onVisibleChanged: {
        if (visible)
            placeInitially()
        sysmon.active = visible
    }

    Rectangle {
        anchors.fill: parent
        radius: 0.45 * monitor.gu
        color: "#ed2b1828"
        border.color: "#6b5968"
        border.width: Math.max(1, 0.1 * monitor.gu)

        // Consume unused clicks without taking keyboard focus from a client.
        MouseArea { anchors.fill: parent }

        Rectangle {
            id: titleBar
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            height: 3.2 * monitor.gu
            radius: parent.radius
            color: "#5E2750"

            Text {
                anchors.left: parent.left
                anchors.leftMargin: 1.1 * monitor.gu
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("System monitor")
                color: "white"
                font.family: "Ubuntu"
                font.pixelSize: 1.35 * monitor.gu
                font.bold: true
            }

            Rectangle {
                z: 2
                anchors.right: parent.right
                anchors.rightMargin: 0.8 * monitor.gu
                anchors.verticalCenter: parent.verticalCenter
                width: 1.65 * monitor.gu
                height: width
                radius: width / 2
                color: closeMouse.pressed ? "#c7461b" : "#E95420"
                border.color: "#44000000"
                border.width: 1
                Text {
                    anchors.centerIn: parent
                    text: "×"
                    color: "white"
                    font.family: "Ubuntu"
                    font.pixelSize: 1.1 * monitor.gu
                }
                MouseArea {
                    id: closeMouse
                    objectName: "sysmonClose"
                    anchors.fill: parent
                    onClicked: monitor.closeRequested()
                }
            }

            MouseArea {
                id: titleDrag
                anchors.fill: parent
                anchors.rightMargin: 3.2 * monitor.gu
                property point startPointer
                property point startWindow
                onPressed: {
                    startPointer = mapToItem(null, mouse.x, mouse.y)
                    startWindow = Qt.point(monitor.x, monitor.y)
                }
                onPositionChanged: {
                    if (!pressed) return
                    var p = mapToItem(null, mouse.x, mouse.y)
                    monitor.x = Math.max(monitor.availableArea.x,
                                         Math.min(monitor.availableArea.x + monitor.availableArea.width - monitor.width,
                                                  startWindow.x + p.x - startPointer.x))
                    monitor.y = Math.max(monitor.availableArea.y,
                                         Math.min(monitor.availableArea.y + monitor.availableArea.height - titleBar.height,
                                                  startWindow.y + p.y - startPointer.y))
                }
            }
        }

        Item {
            id: content
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: titleBar.bottom
            anchors.bottom: parent.bottom
            anchors.margins: 0.7 * monitor.gu

            Text {
                id: cpuLabel
                text: qsTr("CPU")
                color: "#cfc7cd"
                font.family: "Ubuntu"
                font.pixelSize: 1.05 * monitor.gu
                font.bold: true
            }
            Text {
                id: cpuValue
                anchors.left: cpuLabel.left
                anchors.top: cpuLabel.bottom
                text: monitor.percent(sysmon.cpu)
                color: "white"
                font.family: "Ubuntu"
                font.pixelSize: 2.5 * monitor.gu
                font.bold: true
            }
            Canvas {
                renderTarget: Canvas.FramebufferObject
                id: cpuGraph
                anchors.left: cpuValue.right
                anchors.leftMargin: 0.8 * monitor.gu
                anchors.right: parent.right
                anchors.top: cpuLabel.top
                height: 5.5 * monitor.gu
                onPaint: monitor.paintPercent(cpuGraph, "cpu", "#E95420", "#24E95420")
            }

            Grid {
                id: coreGrid
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: cpuGraph.bottom
                anchors.topMargin: 0.35 * monitor.gu
                columns: 2
                columnSpacing: 0.8 * monitor.gu
                rowSpacing: 0.2 * monitor.gu

                Repeater {
                    model: 8
                    Item {
                        width: (coreGrid.width - coreGrid.columnSpacing) / 2
                        height: 0.9 * monitor.gu
                        readonly property real usage: monitor.valueAt(sysmon.cores, index)
                        readonly property real frequency: monitor.valueAt(sysmon.coreMHz, index)
                        Text {
                            width: 2.4 * monitor.gu
                            text: index + (index < 4 ? " L" : (index < 7 ? " B" : " P"))
                            color: "#cfc7cd"
                            font.family: "Ubuntu"
                            font.pixelSize: 0.72 * monitor.gu
                        }
                        Rectangle {
                            x: 2.4 * monitor.gu
                            y: 0.18 * monitor.gu
                            width: 3.2 * monitor.gu
                            height: 0.48 * monitor.gu
                            color: "#35ffffff"
                            Rectangle {
                                width: parent.width * Math.max(0, Math.min(100, usage)) / 100
                                height: parent.height
                                color: index === 7 ? "#E95420" : "#b16b9f"
                            }
                        }
                        Text {
                            anchors.right: parent.right
                            text: frequency < 0 ? "—" : Math.round(frequency) + "M"
                            color: "#cfc7cd"
                            font.family: "Ubuntu"
                            font.pixelSize: 0.68 * monitor.gu
                        }
                    }
                }
            }

            Item {
                id: gpuBox
                anchors.left: parent.left
                anchors.top: coreGrid.bottom
                anchors.topMargin: 0.55 * monitor.gu
                width: (parent.width - 0.8 * monitor.gu) / 2
                height: 7.3 * monitor.gu
                Text {
                    id: gpuHeading
                    text: qsTr("GPU")
                    color: "#cfc7cd"
                    font.family: "Ubuntu"
                    font.pixelSize: 0.95 * monitor.gu
                    font.bold: true
                }
                Text {
                    anchors.right: parent.right
                    text: monitor.mhz(sysmon.gpuMHz)
                    color: "#cfc7cd"
                    font.family: "Ubuntu"
                    font.pixelSize: 0.72 * monitor.gu
                }
                Text {
                    id: gpuValue
                    anchors.top: gpuHeading.bottom
                    text: monitor.percent(sysmon.gpu)
                    color: "white"
                    font.family: "Ubuntu"
                    font.pixelSize: 1.65 * monitor.gu
                    font.bold: true
                }
                Canvas {
                    renderTarget: Canvas.FramebufferObject
                    id: gpuGraph
                    anchors.left: gpuValue.right
                    anchors.leftMargin: 0.5 * monitor.gu
                    anchors.right: parent.right
                    anchors.top: gpuHeading.bottom
                    height: 4 * monitor.gu
                    onPaint: monitor.paintPercent(gpuGraph, "gpu", "#b16b9f", "#24b16b9f")
                }
            }

            Item {
                id: memoryBox
                anchors.left: gpuBox.right
                anchors.leftMargin: 0.8 * monitor.gu
                anchors.top: gpuBox.top
                anchors.right: parent.right
                height: gpuBox.height
                Text {
                    id: memoryHeading
                    text: qsTr("MEMORY")
                    color: "#cfc7cd"
                    font.family: "Ubuntu"
                    font.pixelSize: 0.95 * monitor.gu
                    font.bold: true
                }
                Text {
                    anchors.right: parent.right
                    text: monitor.gib(sysmon.memUsedMB) + " / " + monitor.gib(sysmon.memTotalMB)
                    color: "white"
                    font.family: "Ubuntu"
                    font.pixelSize: 0.72 * monitor.gu
                }
                Rectangle {
                    id: memoryBar
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: memoryHeading.bottom
                    anchors.topMargin: 0.3 * monitor.gu
                    height: 0.55 * monitor.gu
                    color: "#35ffffff"
                    Rectangle {
                        height: parent.height
                        width: parent.width * Math.max(0, Math.min(1, sysmon.memTotalMB > 0
                                                                  ? sysmon.memUsedMB / sysmon.memTotalMB : 0))
                        color: "#E95420"
                    }
                }
                Canvas {
                    renderTarget: Canvas.FramebufferObject
                    id: memoryGraph
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: memoryBar.bottom
                    anchors.topMargin: 0.25 * monitor.gu
                    height: 3.55 * monitor.gu
                    onPaint: monitor.paintPercent(memoryGraph, "mem", "#E95420", "#20E95420")
                }
                Text {
                    anchors.left: parent.left
                    anchors.top: memoryGraph.bottom
                    anchors.topMargin: 0.15 * monitor.gu
                    visible: sysmon.swapTotalMB > 0
                    text: qsTr("Swap %1 / %2").arg(monitor.gib(sysmon.swapUsedMB)).arg(monitor.gib(sysmon.swapTotalMB))
                    color: "#cfc7cd"
                    font.family: "Ubuntu"
                    font.pixelSize: 0.7 * monitor.gu
                }
            }

            Row {
                id: temperatures
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: gpuBox.bottom
                spacing: 1.2 * monitor.gu
                Repeater {
                    model: [ { label: qsTr("CPU"), value: sysmon.cpuTempC },
                             { label: qsTr("GPU"), value: sysmon.gpuTempC },
                             { label: qsTr("Battery"), value: sysmon.batteryTempC } ]
                    Text {
                        text: modelData.label + " " + monitor.temperature(modelData.value)
                        color: monitor.temperatureColor(modelData.value)
                        font.family: "Ubuntu"
                        font.pixelSize: 0.82 * monitor.gu
                    }
                }
            }

            Item {
                id: networkBox
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: temperatures.bottom
                anchors.topMargin: 0.35 * monitor.gu
                height: 5.7 * monitor.gu
                Text {
                    id: networkHeading
                    text: qsTr("NETWORK")
                    color: "#cfc7cd"
                    font.family: "Ubuntu"
                    font.pixelSize: 0.95 * monitor.gu
                    font.bold: true
                }
                Text {
                    anchors.left: networkHeading.right
                    anchors.leftMargin: 0.8 * monitor.gu
                    text: "↓ " + monitor.rate(sysmon.netRxKBs)
                    color: "#62c5ff"
                    font.family: "Ubuntu"
                    font.pixelSize: 0.8 * monitor.gu
                }
                Text {
                    anchors.right: parent.right
                    text: "↑ " + monitor.rate(sysmon.netTxKBs)
                    color: "#E95420"
                    font.family: "Ubuntu"
                    font.pixelSize: 0.8 * monitor.gu
                }
                Canvas {
                    renderTarget: Canvas.FramebufferObject
                    id: networkGraph
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: networkHeading.bottom
                    anchors.topMargin: 0.25 * monitor.gu
                    height: 4 * monitor.gu
                    onPaint: monitor.paintNetwork(networkGraph)
                }
            }

            Text {
                id: footer
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: networkBox.bottom
                text: qsTr("Load %1").arg(sysmon.loadAvg || "—") + "    " + qsTr("Up %1").arg(sysmon.uptime || "—")
                color: "#cfc7cd"
                font.family: "Ubuntu"
                font.pixelSize: 0.78 * monitor.gu
                elide: Text.ElideRight
            }

            Text {
                id: processesHeading
                anchors.left: parent.left
                anchors.top: footer.bottom
                anchors.topMargin: 0.25 * monitor.gu
                text: qsTr("TOP PROCESSES")
                color: "#cfc7cd"
                font.family: "Ubuntu"
                font.pixelSize: 0.9 * monitor.gu
                font.bold: true
            }
            Column {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: processesHeading.bottom
                spacing: 0.02 * monitor.gu
                Repeater {
                    model: sysmon.topProcesses || []
                    Item {
                        width: parent.width
                        height: 0.82 * monitor.gu
                        Text {
                            anchors.left: parent.left
                            width: parent.width - 10 * monitor.gu
                            text: modelData.name || "—"
                            color: "#eeeeee"
                            elide: Text.ElideRight
                            font.family: "Ubuntu"
                            font.pixelSize: 0.7 * monitor.gu
                        }
                        Text {
                            anchors.right: parent.right
                            text: Number(modelData.cpu).toFixed(1) + "%    " + Math.round(Number(modelData.memMB)) + " MB"
                            color: "#cfc7cd"
                            font.family: "Ubuntu"
                            font.pixelSize: 0.7 * monitor.gu
                        }
                    }
                }
            }
        }
    }

    Connections {
        target: sysmon
        function onUpdated() {
            monitor.hist = sysmon.history
            cpuGraph.requestPaint()
            gpuGraph.requestPaint()
            memoryGraph.requestPaint()
            networkGraph.requestPaint()
        }
    }
}
