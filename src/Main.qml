import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import Wexxy

ApplicationWindow {
    id: win
    width: 900
    height: 660
    minimumWidth: 720
    minimumHeight: 520
    visible: !backend.background
    title: "Wexxy"

    // Running in the background for the bar and the wake word, closing the
    // window only hides it.
    onVisibleChanged: backend.setWindowVisible(visible)
    Component.onCompleted: backend.setWindowVisible(visible)
    onClosing: (close) => { if (backend.background) { close.accepted = false; win.hide() } }
    Connections {
        target: backend
        function onWindowRequested(show) {
            if (show) { win.show(); win.raise(); win.requestActivate() } else win.hide()
        }
    }
    color: "#0e0e10"

    Material.theme: Material.Dark
    Material.accent: theme.accent
    Material.roundedScale: theme.radius

    readonly property color panel: "#17171a"
    readonly property color ink: "#e8e8ea"
    readonly property color faint: "#8a8a90"
    readonly property string mono: "monospace"

    property bool helpVisible: false
    property int cardIndex: 0
    property int teachLevel: 0

    // The words under the dolphin while it is busy, and in the status bar.
    function moodText() {
        if (backend.label !== "") return backend.label
        switch (backend.mood) {
        case "listening": return qsTr("listening")
        case "thinking": return backend.mic === "transcribing" ? qsTr("working out what you said") : qsTr("thinking")
        case "working": return qsTr("working")
        case "sleepy": return qsTr("dozing")
        default: return ""
        }
    }

    function flipperText() {
        if (backend.flipperProblem !== "") return backend.flipperProblem
        if (!backend.flipperConnected) return qsTr("Flipper not connected")
        var text = qsTr("Flipper connected")
        if (backend.firmware !== "") text += " · " + backend.firmware
        if (backend.battery >= 0) text += " · " + qsTr("%1%").arg(backend.battery.toLocaleString(Qt.locale(), 'f', 0))
        return text
    }

    Connections {
        target: backend
        function onCardsChanged() { win.cardIndex = 0; win.teachLevel = 0 }
    }

    Shortcut { sequence: "?"; context: Qt.ApplicationShortcut; onActivated: win.helpVisible = !win.helpVisible }
    Shortcut { sequence: "Q"; context: Qt.ApplicationShortcut; onActivated: backend.background ? win.hide() : Qt.quit() }
    Shortcut { sequence: "W"; context: Qt.ApplicationShortcut; onActivated: backend.toggleWake() }
    Shortcut { sequence: "D"; context: Qt.ApplicationShortcut; onActivated: backend.toggleDesktop() }
    Shortcut { sequence: "L"; context: Qt.ApplicationShortcut; onActivated: backend.toggleLocal() }
    Shortcut { sequence: "C"; context: Qt.ApplicationShortcut; onActivated: backend.toggleConversation() }
    Shortcut { sequence: "T"; context: Qt.ApplicationShortcut; onActivated: backend.toggleWatch() }
    // While he is waiting for an OK, these answer him.
    Shortcut { sequence: "Return"; context: Qt.ApplicationShortcut; enabled: backend.confirmText !== "" && !input.activeFocus; onActivated: backend.answerConfirm("yes") }
    Shortcut { sequence: "A"; context: Qt.ApplicationShortcut; enabled: backend.confirmText !== ""; onActivated: backend.answerConfirm("always") }
    Shortcut { sequence: "N"; context: Qt.ApplicationShortcut; enabled: backend.confirmText !== ""; onActivated: backend.answerConfirm("no") }
    Shortcut { sequence: "/"; context: Qt.ApplicationShortcut; onActivated: input.forceActiveFocus() }
    Shortcut { sequence: "M"; context: Qt.ApplicationShortcut; onActivated: backend.toggleMute() }
    Shortcut { sequence: "F"; context: Qt.ApplicationShortcut; onActivated: backend.toggleFlipperSpeaker() }
    Shortcut { sequence: "Y"; context: Qt.ApplicationShortcut; onActivated: backend.copyCard(win.cardIndex) }
    Shortcut { sequence: "1"; context: Qt.ApplicationShortcut; onActivated: win.teachLevel = 0 }
    Shortcut { sequence: "2"; context: Qt.ApplicationShortcut; onActivated: win.teachLevel = 1 }
    Shortcut { sequence: "3"; context: Qt.ApplicationShortcut; onActivated: win.teachLevel = 2 }
    Shortcut {
        sequence: "Tab"; context: Qt.ApplicationShortcut
        enabled: backend.cards.length > 0
        onActivated: win.cardIndex = (win.cardIndex + 1) % backend.cards.length
    }
    Shortcut {
        sequence: "Shift+Tab"; context: Qt.ApplicationShortcut
        enabled: backend.cards.length > 0
        onActivated: win.cardIndex = (win.cardIndex + backend.cards.length - 1) % backend.cards.length
    }
    Shortcut { sequence: "Down"; context: Qt.ApplicationShortcut; onActivated: cardScroll.scrollBy(48) }
    Shortcut { sequence: "Up"; context: Qt.ApplicationShortcut; onActivated: cardScroll.scrollBy(-48) }
    Shortcut {
        sequence: "Escape"; context: Qt.ApplicationShortcut
        onActivated: {
            if (win.helpVisible) win.helpVisible = false
            else if (backend.confirmText !== "") backend.answerConfirm("no")
            else if (input.activeFocus) keys.forceActiveFocus()
            else backend.cancel()
        }
    }

    // Right-to-left languages mirror the window; the Translator sets the
    // application's layout direction.
    Item {
        id: keys
        anchors.fill: parent
        focus: true
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true

        // Space is push-to-talk: hold to speak, let go to send. A Shortcut
        // can't see the release, so the keys are handled here.
        Keys.onPressed: (event) => {
            if (event.key === Qt.Key_Space && !event.isAutoRepeat) { backend.pttStart(); event.accepted = true }
        }
        Keys.onReleased: (event) => {
            if (event.key === Qt.Key_Space && !event.isAutoRepeat) { backend.pttStop(); event.accepted = true }
        }

        // Tiled into a small slot, the window can be shorter than its
        // content; it scrolls then, so nothing ends up out of reach.
        Flickable {
            id: page
            anchors.fill: parent
            contentHeight: Math.max(height, 560)
            boundsBehavior: Flickable.StopAtBounds
            clip: true

        ColumnLayout {
            width: page.width - 32
            height: page.contentHeight - 32
            x: 16
            y: 16
            spacing: 12

            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 16

                // Left: the dolphin, the Flipper's own screen, and the mic.
                ColumnLayout {
                    Layout.preferredWidth: 256
                    Layout.maximumWidth: 256
                    Layout.fillHeight: true
                    spacing: 6

                    Lcd {
                        Layout.preferredWidth: 256
                        Layout.preferredHeight: 128
                        mood: backend.mood
                        backlight: theme.accent
                        ink: "#0e0e10"
                        // What the microphone hears, and the wait before a
                        // hands-free clip is sent running out.
                        levels: backend.micLevels
                        countdown: backend.sendIn
                    }
                    Text {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 18
                        horizontalAlignment: Text.AlignHCenter
                        elide: Text.ElideRight
                        text: win.moodText()
                        color: win.faint
                        font.family: win.mono
                        font.pixelSize: 12
                    }

                    // The connected Flipper's screen, mirrored live.
                    Lcd {
                        id: mirror
                        Layout.preferredWidth: 256
                        Layout.preferredHeight: 128
                        frame: backend.screen
                        backlight: backend.screen.byteLength > 0 ? theme.accent : win.panel
                        ink: "#0e0e10"
                        Text {
                            anchors.fill: parent
                            anchors.margins: 12
                            visible: backend.screen.byteLength === 0
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                            wrapMode: Text.WordWrap
                            text: backend.flipperProblem !== "" ? backend.flipperProblem
                                : backend.flipperConnected ? qsTr("Waiting for the Flipper's screen")
                                : qsTr("Plug in a Flipper to see its screen here")
                            color: win.faint
                            font.family: win.mono
                            font.pixelSize: 12
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Rectangle {
                            width: 8; height: 8; radius: 4
                            color: backend.flipperConnected ? theme.accent : "#3a3a40"
                        }
                        Text {
                            Layout.fillWidth: true
                            text: win.flipperText()
                            color: win.faint
                            font.family: win.mono
                            font.pixelSize: 12
                            elide: Text.ElideRight
                        }
                    }

                    Item { Layout.fillHeight: true }

                    // Push-to-talk for the mouse, and the place that says so
                    // when voice can't work.
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: micText.implicitHeight + 20
                        radius: theme.radius
                        color: backend.mic === "recording" ? theme.accent : win.panel
                        border.color: backend.mic === "recording" ? theme.accent : "#2a2a2f"
                        Text {
                            id: micText
                            anchors.fill: parent
                            anchors.margins: 10
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                            wrapMode: Text.WordWrap
                            text: backend.micProblem !== "" ? backend.micProblem
                                : backend.mic === "recording" && backend.handsFree ? qsTr("Listening. I'll answer when you stop talking, or click to send now")
                                : backend.mic === "recording" ? qsTr("Listening. Let go of Space, or click, to send")
                                : backend.mic === "transcribing" ? qsTr("Working out what you said")
                                : qsTr("Hold Space to talk, or click here")
                            color: backend.mic === "recording" ? theme.accentForeground : win.ink
                            font.family: win.mono
                            font.pixelSize: 12
                        }
                        TapHandler { onTapped: { keys.forceActiveFocus(); backend.pttToggle() } }
                    }
                }

                // Right: the conversation.
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 12

                    // The speech bubble: what was heard, then the reply typed
                    // in time with the chirps.
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 128
                        color: win.panel
                        radius: theme.radius
                        border.color: backend.mood === "listening" ? theme.accent : "#2a2a2f"
                        border.width: 1

                        ColumnLayout {
                            anchors.fill: parent
                            anchors.margins: 14
                            spacing: 8
                            Text {
                                Layout.fillWidth: true
                                visible: backend.heard !== ""
                                text: qsTr("You: %1").arg(backend.heard)
                                color: win.faint
                                font.family: win.mono
                                font.pixelSize: 13
                                elide: Text.ElideRight
                                maximumLineCount: 2
                                wrapMode: Text.WordWrap
                            }
                            Text {
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                text: backend.line !== "" ? backend.line.substring(0, backend.revealed)
                                    : backend.heard === "" ? qsTr("Hold Space and talk to me, or press / to type.") : ""
                                color: backend.line !== "" ? win.ink : win.faint
                                font.family: win.mono
                                font.pixelSize: 18
                                wrapMode: Text.WordWrap
                                elide: Text.ElideRight
                            }
                        }
                    }

                    // Something the user has to fix: a missing key, tool, or device.
                    Rectangle {
                        Layout.fillWidth: true
                        visible: backend.notice !== "" && backend.notice !== backend.line
                        implicitHeight: noticeText.implicitHeight + 16
                        color: "transparent"
                        radius: theme.radius
                        border.color: theme.accent
                        border.width: 1
                        Text {
                            id: noticeText
                            anchors.fill: parent
                            anchors.margins: 8
                            text: backend.notice
                            color: win.ink
                            font.family: win.mono
                            font.pixelSize: 13
                            wrapMode: Text.WordWrap
                        }
                    }

                    // Card tabs, then the card in view.
                    Flow {
                        Layout.fillWidth: true
                        visible: backend.cards.length > 1
                        spacing: 6
                        Repeater {
                            model: backend.cards
                            Rectangle {
                                required property var modelData
                                required property int index
                                width: tabText.implicitWidth + 20
                                height: 26
                                radius: Math.min(4, theme.radius)
                                color: index === win.cardIndex ? theme.accent : win.panel
                                Text {
                                    id: tabText
                                    anchors.centerIn: parent
                                    text: modelData.title
                                    color: index === win.cardIndex ? theme.accentForeground : win.faint
                                    font.family: win.mono
                                    font.pixelSize: 12
                                }
                                TapHandler { onTapped: win.cardIndex = index }
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        color: backend.cards.length > 0 ? win.panel : "transparent"
                        radius: theme.radius
                        clip: true

                        Flickable {
                            id: cardScroll
                            anchors.fill: parent
                            anchors.margins: 14
                            contentHeight: card.implicitHeight
                            boundsBehavior: Flickable.StopAtBounds
                            function scrollBy(amount) {
                                contentY = Math.max(0, Math.min(Math.max(0, contentHeight - height), contentY + amount))
                            }
                            ResultCard {
                                id: card
                                width: cardScroll.width
                                visible: backend.cards.length > 0
                                card: backend.cards.length > 0 ? backend.cards[Math.min(win.cardIndex, backend.cards.length - 1)] : ({})
                                level: win.teachLevel
                                titleVisible: backend.cards.length === 1
                                onLevelPicked: (picked) => win.teachLevel = picked
                            }
                        }
                    }

                    Flow {
                        Layout.fillWidth: true
                        visible: backend.followUps.length > 0
                        spacing: 6
                        Repeater {
                            model: backend.followUps
                            Rectangle {
                                required property string modelData
                                width: Math.min(followText.implicitWidth + 20, keys.width - 320)
                                height: 28
                                radius: Math.min(4, theme.radius)
                                color: "transparent"
                                border.color: "#2a2a2f"
                                Text {
                                    id: followText
                                    anchors.fill: parent
                                    anchors.leftMargin: 10
                                    anchors.rightMargin: 10
                                    verticalAlignment: Text.AlignVCenter
                                    text: modelData
                                    color: win.ink
                                    font.family: win.mono
                                    font.pixelSize: 12
                                    elide: Text.ElideRight
                                }
                                TapHandler { onTapped: backend.say(modelData) }
                            }
                        }
                    }

                    TextField {
                        id: input
                        Layout.fillWidth: true
                        placeholderText: qsTr("Ask the dolphin")
                        font.family: win.mono
                        Material.roundedScale: theme.radius
                        onAccepted: {
                            backend.say(text)
                            text = ""
                            keys.forceActiveFocus()
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 12
                Text {
                    Layout.fillWidth: true
                    text: (backend.muted ? qsTr("Chirps muted")
                        : backend.flipperSpeaker ? qsTr("Chirps from the Flipper's speaker")
                        : qsTr("Chirps from this computer"))
                        + (backend.wakeProblem !== "" ? " · " + backend.wakeProblem
                           : backend.wakeListening ? " · " + qsTr("Say “%1”").arg(backend.wakePhrase) : "")
                        + (backend.conversation ? "" : " · " + qsTr("One question at a time"))
                        + (backend.watching ? " · " + qsTr("Watching for tags") : "")
                        + (backend.project !== "" ? " · " + qsTr("Project: %1").arg(backend.project) : "")
                    color: backend.muted || backend.wakeProblem !== "" ? theme.accent : win.faint
                    font.family: win.mono
                    font.pixelSize: 12
                    elide: Text.ElideRight
                }
                Text {
                    // Click, or L: Claude or the model on your own server.
                    text: (backend.localEnabled ? qsTr("local") + " · " : "") + backend.model
                    color: backend.localEnabled ? theme.accent : win.faint
                    TapHandler { onTapped: backend.toggleLocal() }
                    font.family: win.mono
                    font.pixelSize: 12
                }
                Text {
                    text: qsTr("? for keys")
                    color: win.faint
                    font.family: win.mono
                    font.pixelSize: 12
                }
            }
        }
        }

        // An action waiting for a yes: what he wants to do, and with what.
        Rectangle {
            anchors.fill: parent
            visible: backend.confirmText !== ""
            color: "#e60e0e10"

            Rectangle {
                anchors.centerIn: parent
                width: Math.min(parent.width - 48, backend.confirmDiff.length > 0 ? 760 : 520)
                height: confirmColumn.implicitHeight + 40
                color: win.panel
                radius: theme.radius
                border.color: theme.accent

                ColumnLayout {
                    id: confirmColumn
                    anchors.fill: parent
                    anchors.margins: 20
                    spacing: 12
                    Text {
                        Layout.fillWidth: true
                        text: backend.confirmText
                        color: theme.accent
                        font.family: win.mono
                        font.pixelSize: 16
                        font.bold: true
                        wrapMode: Text.WordWrap
                    }
                    // A change to a file: the diff he wants to make.
                    Flickable {
                        Layout.fillWidth: true
                        Layout.preferredHeight: Math.min(diffColumn.implicitHeight, keys.height - 260)
                        visible: backend.confirmDiff.length > 0
                        contentHeight: diffColumn.implicitHeight
                        boundsBehavior: Flickable.StopAtBounds
                        clip: true
                        Column {
                            id: diffColumn
                            width: parent.width
                            Repeater {
                                model: backend.confirmDiff
                                Text {
                                    required property var modelData
                                    width: diffColumn.width
                                    textFormat: Text.PlainText
                                    text: (modelData[2] || "").padStart(4) + " " + modelData[0] + " " + modelData[1]
                                    color: modelData[0] === "+" ? "#7bd88f" : modelData[0] === "-" ? "#ff7b72" : win.faint
                                    font.family: win.mono
                                    font.pixelSize: 13
                                    wrapMode: Text.WrapAnywhere
                                }
                            }
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        visible: backend.confirmDetail !== "" && backend.confirmDiff.length === 0
                        textFormat: Text.PlainText
                        text: backend.confirmDetail
                        color: win.ink
                        font.family: win.mono
                        font.pixelSize: 13
                        wrapMode: Text.WrapAnywhere
                        maximumLineCount: 10
                        elide: Text.ElideRight
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 8
                        Repeater {
                            model: [
                                { key: "Enter", label: qsTr("Yes, once"), answer: "yes" },
                                { key: "A", label: qsTr("Always for this kind"), answer: "always" },
                                { key: "N", label: qsTr("No"), answer: "no" }
                            ].filter(function(choice) { return choice.answer !== "always" || backend.confirmDiff.length === 0 })
                            Rectangle {
                                required property var modelData
                                width: answerText.implicitWidth + 24
                                height: 30
                                radius: Math.min(4, theme.radius)
                                color: modelData.answer === "yes" ? theme.accent : "transparent"
                                border.color: "#2a2a2f"
                                Text {
                                    id: answerText
                                    anchors.centerIn: parent
                                    text: modelData.key + "  " + modelData.label
                                    color: modelData.answer === "yes" ? theme.accentForeground : win.ink
                                    font.family: win.mono
                                    font.pixelSize: 13
                                }
                                TapHandler { onTapped: backend.answerConfirm(modelData.answer) }
                            }
                        }
                    }
                }
            }
        }

        // Every shortcut, on ?.
        Rectangle {
            anchors.fill: parent
            visible: win.helpVisible
            color: "#e60e0e10"
            TapHandler { onTapped: win.helpVisible = false }

            Rectangle {
                anchors.centerIn: parent
                width: Math.min(parent.width - 48, 520)
                height: helpGrid.implicitHeight + 40
                color: win.panel
                radius: theme.radius
                border.color: "#2a2a2f"

                GridLayout {
                    id: helpGrid
                    anchors.fill: parent
                    anchors.margins: 20
                    columns: 2
                    columnSpacing: 20
                    rowSpacing: 8
                    Repeater {
                        model: ["Space", "/", "Esc", "Tab", "↑ ↓", "1 2 3", "Y", "M", "F", "W", "C", "T", "D", "L", "?", "Q"]
                        Text {
                            required property string modelData
                            required property int index
                            Layout.row: index
                            Layout.column: 0
                            text: modelData
                            color: theme.accent
                            font.family: win.mono
                            font.pixelSize: 14
                        }
                    }
                    Repeater {
                        model: [
                            qsTr("Hold to talk, let go to send"), qsTr("Type a question"),
                            qsTr("Stop the dolphin, or leave the text box"), qsTr("Next card"),
                            qsTr("Scroll the card"), qsTr("Basics, bytes, protocol"),
                            qsTr("Copy the card as Markdown"), qsTr("Mute the chirps"),
                            qsTr("Chirp from the Flipper or this computer"),
                            qsTr("Turn the wake word on or off"),
                            qsTr("Keep listening while and after he answers, or not"),
                            qsTr("Watch for tags on the Flipper, or stop"),
                            qsTr("Let him see your screen, or not"),
                            qsTr("Think with Claude or your local model"),
                            qsTr("Show these keys"), qsTr("Quit")
                        ]
                        Text {
                            required property string modelData
                            required property int index
                            Layout.row: index
                            Layout.column: 1
                            Layout.fillWidth: true
                            text: modelData
                            color: win.ink
                            font.family: win.mono
                            font.pixelSize: 14
                            wrapMode: Text.WordWrap
                        }
                    }
                }
            }
        }
    }
}
