import QtQuick
import QtQuick.Layouts

// One result card. Rows of label and value for kv, bits, hex, and table
// cards; three teaching levels for explain; plain text for alert and note.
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
        model: root.kind === "explain" || root.kind === "alert" || root.kind === "note" ? [] : root.rows
        RowLayout {
            required property var modelData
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
                color: root.kind === "bits" || root.kind === "hex" ? theme.accent : "#e8e8ea"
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
