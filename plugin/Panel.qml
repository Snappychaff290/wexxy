import QtQuick
import Quickshell
import Quickshell.Io
import qs.Commons
import qs.Commons as Commons
import qs.Ui
import "Model.js" as Model

// Wexbide on the bar. Wexxy does the work (voice, Claude, the Flipper) in a
// background process; this is a small window onto it. It follows Wexxy's
// state over its control socket and sends it a handful of fixed commands.
//
// Everything that arrives over the socket goes through Model.parseState and
// is only ever shown as plain text. Commands are fixed argv lists.
Panel {
  id: root
  moduleName: "snappy.wexbide"
  ipcTarget: "snappy.wexbide"
  manageIpc: false

  Commons.Translations { id: strings; directory: Qt.resolvedUrl("i18n") }

  readonly property bool autostart: setting("autostart", true) !== false
  readonly property string socketPath: Quickshell.env("XDG_RUNTIME_DIR") + "/wexxy.sock"

  property var state: null
  property bool starting: false
  // The key bind can arrive before Wexxy is up; the request waits for it.
  property bool talkPending: false
  property int frame: 0
  readonly property bool online: link.connected && state !== null

  readonly property color fg: root.bar ? root.bar.foreground : Commons.Color.foreground
  readonly property color dim: Qt.darker(fg, 1.4)
  readonly property string fontFamily: root.bar ? root.bar.fontFamily : Style.font.family

  readonly property string hint: !online ? (starting ? strings.t("starting") : strings.t("offline"))
    : state.micProblem !== "" ? state.micProblem
    : state.mic === "recording" ? strings.t("hintListening")
    : state.mic === "transcribing" ? strings.t("hintTranscribing")
    : state.busy ? strings.t("hintThinking")
    : state.notice !== "" ? state.notice
    : state.wakeProblem !== "" ? state.wakeProblem
    : strings.t("hintIdle") + (state.wakeListening ? " " + strings.t("wakeOn").arg(state.wakePhrase) : "")

  // ---- talking to Wexxy
  function send(name, argument) {
    if (!link.connected) return
    link.write(Model.command(name, argument))
    link.flush()
  }

  function startWexxy() {
    if (root.starting) return
    root.starting = true
    startTimeout.restart()
    Quickshell.execDetached(["uwsm-app", "--", "wexxy", "--background"])
  }

  function talk() {
    if (!root.online) { root.talkPending = true; startWexxy(); return }
    if (root.state.mic === "recording") send("ptt", "stop")
    else send("listen")
  }

  function openWexxy() {
    root.close()
    if (root.online) send("open")
    else Quickshell.execDetached(["uwsm-app", "--", "wexxy"])
  }

  Socket {
    id: link
    path: root.socketPath
    onConnectedChanged: {
      if (connected) {
        root.starting = false
        write(Model.command("subscribe"))
        flush()
      } else {
        root.state = null
      }
    }
    parser: SplitParser {
      onRead: function(data) {
        var parsed = Model.parseState(data)
        if (!parsed) return
        if (!root.state || parsed.animation !== root.state.animation) root.frame = 0
        root.state = parsed
        if (root.talkPending) {
            root.talkPending = false
            if (parsed.mic === "idle") root.send("listen")
        }
      }
    }
  }

  // Keep trying: Wexxy may start after the bar, or be restarted.
  Timer {
    interval: 2000
    running: !link.connected
    repeat: true
    triggeredOnStart: true
    onTriggered: link.connected = true
  }

  Timer {
    id: startTimeout
    interval: 15000
    onTriggered: { root.starting = false; root.talkPending = false }
  }

  // Bring Wexxy up with the bar, so the wake word and the key bind work
  // without opening anything first.
  Timer {
    interval: 3000
    running: root.autostart
    onTriggered: if (!link.connected) root.startWexxy()
  }

  // The dolphin only animates while someone is looking at it.
  Timer {
    interval: root.state ? Math.round(1000 / root.state.rate) : 500
    running: root.opened && root.online && root.state.frames > 1
    repeat: true
    onTriggered: root.frame = (root.frame + 1) % root.state.frames
  }

  ShellIpc {
    target: "snappy.wexbide"
    function open(): void { root.open() }
    function close(): void { root.close() }
    function show(): void { root.open() }
    function hide(): void { root.close() }
    function toggle(): void { root.toggle() }
    function talk(): void { root.open(); root.talk() }
  }

  // ---- bar button
  implicitWidth: button.implicitWidth
  implicitHeight: button.implicitHeight

  BarIconButton {
    id: button
    anchors.fill: parent
    bar: root.bar
    text: "󰍬"
    active: root.online && (root.state.mic !== "idle" || root.state.busy)
    dimmed: !root.online
    tooltipText: root.opened ? "" : root.online ? strings.t("tooltip") : strings.t("tooltipOffline")
    onPressed: function(b) {
      if (b === Qt.RightButton) root.openWexxy()
      else root.toggle()
    }
  }

  KeyboardPanel {
    id: panel
    anchorItem: button
    owner: root
    bar: root.bar
    open: root.opened
    focusTarget: panel.loadedContent
    contentWidth: panel.fittedContentWidth(Style.space(288))
    contentHeight: panel.fittedContentHeight(panel.loadedContentHeight)

    content: PanelKeyCatcher {
      anchors.fill: parent
      implicitHeight: column.implicitHeight
      onCloseRequested: root.close()
      onTabRequested: function(direction) { root.switchPanel(direction) }
      onActivateRequested: root.talk()

      Column {
        id: column
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        spacing: Style.space(10)

        // The Flipper's screen: black ink on the accent, hard pixels.
        Rectangle {
          anchors.horizontalCenter: parent.horizontalCenter
          width: 256
          height: 128
          color: root.online ? Commons.Color.accent : Qt.darker(root.fg, 4)
          border.width: root.online && root.state.mic === "recording" ? 2 : 0
          border.color: root.fg

          Image {
            anchors.fill: parent
            visible: root.online
            source: Model.frameUrl(root.state, root.frame)
            smooth: false
            mipmap: false
            asynchronous: false
            fillMode: Image.PreserveAspectFit
          }
        }

        Text {
          width: parent.width
          visible: root.online && root.state.heard !== ""
          textFormat: Text.PlainText
          text: root.online ? strings.t("you").arg(root.state.heard) : ""
          color: root.dim
          font.family: root.fontFamily
          font.pixelSize: Style.font.caption
          wrapMode: Text.Wrap
          maximumLineCount: 2
          elide: Text.ElideRight
        }

        Text {
          width: parent.width
          visible: root.online && root.state.line !== ""
          textFormat: Text.PlainText
          text: root.online ? root.state.line.substring(0, root.state.revealed) : ""
          color: root.fg
          font.family: root.fontFamily
          font.pixelSize: Style.font.body
          wrapMode: Text.Wrap
        }

        // Something he wants to do that needs a yes first.
        Column {
          width: parent.width
          visible: root.online && root.state.confirmText !== ""
          spacing: Style.space(6)

          Text {
            width: parent.width
            textFormat: Text.PlainText
            text: root.online ? root.state.confirmText : ""
            color: root.fg
            font.family: root.fontFamily
            font.pixelSize: Style.font.body
            font.bold: true
            wrapMode: Text.Wrap
          }
          Text {
            width: parent.width
            visible: root.online && root.state.confirmDetail !== ""
            textFormat: Text.PlainText
            text: root.online ? root.state.confirmDetail : ""
            color: root.dim
            font.family: root.fontFamily
            font.pixelSize: Style.font.caption
            wrapMode: Text.WrapAnywhere
            maximumLineCount: 6
            elide: Text.ElideRight
          }
          Flow {
            width: parent.width
            spacing: Style.space(8)
            Button { text: strings.t("confirmYes"); bordered: true; selected: true; foreground: root.fg; onClicked: root.send("confirm", "yes") }
            Button { text: strings.t("confirmAlways"); bordered: true; foreground: root.fg; onClicked: root.send("confirm", "always") }
            Button { text: strings.t("confirmNo"); bordered: true; foreground: root.fg; onClicked: root.send("confirm", "no") }
          }
        }

        Text {
          width: parent.width
          visible: !(root.online && root.state.confirmText !== "")
          textFormat: Text.PlainText
          text: root.hint
          color: root.dim
          font.family: root.fontFamily
          font.pixelSize: Style.font.caption
          wrapMode: Text.Wrap
        }

        Flow {
          width: parent.width
          spacing: Style.space(8)

          Button {
            text: !root.online ? strings.t("start")
              : root.state.mic === "recording" ? strings.t("stop") : strings.t("talk")
            bordered: true
            foreground: root.fg
            enabled: !root.starting
            onClicked: root.talk()
          }

          // The wake word is a switch: off, the microphone is only ever
          // opened by the key or the Talk button.
          Button {
            visible: root.online
            text: root.online && root.state.wakeEnabled ? strings.t("wakeIsOn") : strings.t("wakeIsOff")
            selected: root.online && root.state.wakeEnabled
            bordered: true
            foreground: root.fg
            onClicked: root.send("wake", "toggle")
          }

          // His view of the desktop is a switch too: off, he has no way to
          // list windows, look at the screen, or read the selection.
          Button {
            visible: root.online && root.state.desktopAvailable
            text: root.state.desktopEnabled ? strings.t("desktopIsOn") : strings.t("desktopIsOff")
            selected: root.state.desktopEnabled
            bordered: true
            foreground: root.fg
            onClicked: root.send("desktop", "toggle")
          }

          // Claude, or the model on your own Ollama server.
          Button {
            visible: root.online
            text: root.online && root.state.localEnabled ? strings.t("localIsOn") : strings.t("localIsOff")
            selected: root.online && root.state.localEnabled
            bordered: true
            foreground: root.fg
            onClicked: root.send("local", "toggle")
          }

          Button {
            text: strings.t("openWexxy")
            bordered: true
            foreground: root.fg
            onClicked: root.openWexxy()
          }
        }
      }
    }
  }
}
