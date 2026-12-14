import QtQuick
import QtQuick.Layouts

// One result card. Rows of label and value for kv, bits, hex, and table
// cards; three teaching levels for explain; plain text for alert and note;
// a drawn pulse train or bars per frequency for signal; two captures side
// by side for compare; the lines taken out and put in for diff.
ColumnLayout {
    id: root
    property var card: ({})
    property int level: 0
    // With several cards the tab strip already names the one in view.
    property bool titleVisible: true
    signal levelPicked(int picked)

    readonly property string kind: card.type || ""
    readonly property var rows: card.rows || []
    readonly property var levels: card.levels || []
    readonly property var trace: card.trace || ({})
    readonly property string mono: "monospace"

    spacing: 10

    Text {
        Layout.fillWidth: true
        visible: root.titleVisible
        text: root.card.title || ""
        color: theme.accent
        font.family: root.mono
        font.pixelSize: 15
        font.bold: true
        wrapMode: Text.WordWrap
    }

    // kv, bits, hex, table
    Repeater {
        model: root.kind === "explain" || root.kind === "alert" || root.kind === "note" || root.kind === "signal"
               || root.kind === "diff" ? [] : root.rows
        RowLayout {
            required property var modelData
            required property int index
            // compare: the rows where the two captures differ stand out.
            readonly property bool marked: root.kind === "compare" && (root.card.marks || [])[index] === true
            Layout.fillWidth: true
            spacing: 14
            Text {
                Layout.preferredWidth: root.kind === "hex" ? 56 : Math.min(190, root.width * 0.38)
                Layout.alignment: Qt.AlignTop
                text: modelData[0] || ""
                color: "#8a8a90"
                font.family: root.mono
                font.pixelSize: 13
                wrapMode: Text.WordWrap
            }
            Text {
                Layout.fillWidth: true
                Layout.alignment: Qt.AlignTop
                text: modelData.slice(1).join("   ")
                color: root.kind === "bits" || root.kind === "hex" || marked ? theme.accent : "#e8e8ea"
                font.family: root.mono
                font.pixelSize: 13
                wrapMode: Text.WrapAnywhere
            }
        }
    }

    // explain: pick a level with 1, 2, 3 or by tapping
    Flow {
        Layout.fillWidth: true
        visible: root.kind === "explain"
        spacing: 6
        Repeater {
            model: [qsTr("Basics"), qsTr("Bytes"), qsTr("Protocol")]
            Rectangle {
                required property string modelData
                required property int index
                width: levelText.implicitWidth + 22
                height: 26
                radius: Math.min(4, theme.radius)
                color: index === root.level ? theme.accent : "transparent"
                border.color: "#2a2a2f"
                Text {
                    id: levelText
                    anchors.centerIn: parent
                    text: (index + 1) + " " + modelData
                    color: index === root.level ? theme.accentForeground : "#8a8a90"
                    font.family: root.mono
                    font.pixelSize: 12
                }
                TapHandler { onTapped: root.levelPicked(index) }
            }
        }
    }
    Text {
        Layout.fillWidth: true
        visible: root.kind === "explain"
        text: root.levels[root.level] || ""
        color: "#e8e8ea"
        font.family: root.mono
        font.pixelSize: 14
        lineHeight: 1.25
        wrapMode: Text.WordWrap
    }

    // diff: what a change to a file took out (red) and put in (green), with
    // a little of what is around it and the line numbers.
    Repeater {
        model: root.kind === "diff" ? root.rows : []
        RowLayout {
            required property var modelData
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.preferredWidth: 38
                horizontalAlignment: Text.AlignRight
                text: modelData[2] || ""
                color: "#5a5a60"
                font.family: root.mono
                font.pixelSize: 12
            }
            Text {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: modelData[0] + " " + modelData[1]
                color: modelData[0] === "+" ? "#7bd88f" : modelData[0] === "-" ? "#ff7b72" : "#8a8a90"
                font.family: root.mono
                font.pixelSize: 13
                wrapMode: Text.WrapAnywhere
            }
        }
    }

    // signal: a pulse train like a scope trace, high for a mark and low for
    // a space, wrapped into as many rows as it takes for the shortest pulse
    // to stay a few pixels wide. Each named part is labelled under where it
    // starts; check bits are drawn in the accent.
    Canvas {
        id: scope
        Layout.fillWidth: true
        visible: root.kind === "signal" && root.trace.kind === "pulses"
        readonly property var pulses: root.trace.pulses || []
        readonly property var segments: root.trace.segments || []
        readonly property real total: root.trace.total || 0
        readonly property real pxPer: total > 0 && width > 0 ? Math.max(width / total, 3 / (root.trace.shortest || 1)) : 0
        readonly property real perRow: pxPer > 0 ? width / pxPer : 1
        readonly property int rowCount: total > 0 ? Math.max(1, Math.ceil(total / perRow - 0.001)) : 0
        readonly property int rowHeight: 56
        readonly property color accent: theme.accent
        Layout.preferredHeight: visible ? rowCount * rowHeight : 0

        onPulsesChanged: requestPaint()
        onPxPerChanged: requestPaint()
        onAccentChanged: requestPaint()
        onVisibleChanged: requestPaint()

        onPaint: {
            var ctx = getContext("2d")
            ctx.clearRect(0, 0, width, height)
            if (!visible || pxPer <= 0) return
            ctx.lineWidth = 2
            ctx.font = "11px monospace"
            var segment = 0, time = 0, level = -1
            for (var i = 0; i < pulses.length; ++i) {
                var left = pulses[i][1]
                while (left > 0.0001) {
                    while (segment < segments.length - 1 && time >= segments[segment].to - 0.0001) ++segment
                    var row = Math.min(rowCount - 1, Math.floor(time / perRow + 0.0001))
                    var until = Math.min((row + 1) * perRow, time + left)
                    if (segment < segments.length) until = Math.min(until, Math.max(segments[segment].to, time + 0.001))
                    var x0 = (time - row * perRow) * pxPer, x1 = (until - row * perRow) * pxPer
                    var top = row * rowHeight
                    var y = top + (pulses[i][0] ? 6 : 28)
                    ctx.strokeStyle = segment < segments.length && segments[segment].marked ? accent : "#e8e8ea"
                    ctx.beginPath()
                    // The edge from the level before, unless a new row starts here.
                    if (level >= 0 && level !== pulses[i][0] && x0 > 0.5) {
                        ctx.moveTo(x0, top + (level ? 6 : 28))
                        ctx.lineTo(x0, y)
                    } else {
                        ctx.moveTo(x0, y)
                    }
                    ctx.lineTo(x1, y)
                    ctx.stroke()
                    level = pulses[i][0]
                    left -= until - time
                    time = until
                }
            }
            var lastRow = -1, lastEnd = 0
            for (var s = 0; s < segments.length; ++s) {
                var labelRow = Math.min(rowCount - 1, Math.floor(segments[s].from / perRow + 0.0001))
                var x = (segments[s].from - labelRow * perRow) * pxPer
                var wide = ctx.measureText(segments[s].label).width
                if (labelRow !== lastRow) lastEnd = 0
                if (x < lastEnd || x + wide > width) continue
                ctx.fillStyle = segments[s].marked ? accent : "#8a8a90"
                ctx.fillText(segments[s].label, x, labelRow * rowHeight + 46)
                lastRow = labelRow
                lastEnd = x + wide + 1
            }
        }
    }

    // signal: how much was heard on each frequency.
    Repeater {
        model: root.kind === "signal" && root.trace.kind === "bars" ? root.trace.bars : []
        RowLayout {
            required property var modelData
            Layout.fillWidth: true
            spacing: 14
            Text {
                Layout.preferredWidth: 110
                text: modelData.label
                color: "#8a8a90"
                font.family: root.mono
                font.pixelSize: 13
            }
            Rectangle {
                Layout.fillWidth: true
                height: 12
                color: "#2a2a2f"
                Rectangle {
                    width: parent.width * modelData.value
                    height: parent.height
                    color: theme.accent
                }
            }
            Text {
                Layout.preferredWidth: 40
                horizontalAlignment: Text.AlignRight
                text: modelData.text
                color: "#e8e8ea"
                font.family: root.mono
                font.pixelSize: 13
            }
        }
    }

    Text {
        Layout.fillWidth: true
        visible: root.kind === "signal"
        text: root.card.text || ""
        color: "#8a8a90"
        font.family: root.mono
        font.pixelSize: 12
        wrapMode: Text.WordWrap
    }

    Text {
        Layout.fillWidth: true
        visible: root.kind === "alert" || root.kind === "note"
        text: root.card.text || ""
        color: "#e8e8ea"
        font.family: root.mono
        font.pixelSize: 14
        wrapMode: Text.WordWrap
    }
}
