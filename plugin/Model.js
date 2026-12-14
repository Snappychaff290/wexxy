.pragma library

// Wexxy sends its state as one JSON object per line. Everything in it is
// treated as untrusted: this turns a line into a plain object with known
// keys, bounded strings, and safe file names, or null when it isn't state.

var MOODS = ["idle", "listening", "thinking", "working", "happy", "excited",
             "teaching", "confused", "worried", "proud", "sleepy"]
var MICS = ["idle", "recording", "transcribing"]

function text(value, limit) {
  return typeof value === "string" ? value.slice(0, limit) : ""
}

function parseState(line) {
  var data
  try { data = JSON.parse(String(line)) } catch (e) { return null }
  var s = data && data.state
  if (!s || typeof s !== "object") return null
  var a = s.animation && typeof s.animation === "object" ? s.animation : {}
  var w = s.wake && typeof s.wake === "object" ? s.wake : {}
  var d = s.desktop && typeof s.desktop === "object" ? s.desktop : {}
  var c = s.confirm && typeof s.confirm === "object" ? s.confirm : {}
  var f = s.flipper && typeof s.flipper === "object" ? s.flipper : {}
  var line_ = text(s.line, 400)
  var revealed = Math.floor(Number(s.revealed))
  return {
    mood: MOODS.indexOf(s.mood) >= 0 ? s.mood : "idle",
    label: text(s.label, 80),
    heard: text(s.heard, 400),
    line: line_,
    revealed: revealed >= 0 && revealed <= line_.length ? revealed : line_.length,
    mic: MICS.indexOf(s.mic) >= 0 ? s.mic : "idle",
    micProblem: text(s.mic_problem, 200),
    busy: s.busy === true,
    notice: text(s.notice, 200),
    // Frames are loaded from disk, so the names that build the path may
    // only be what Wexxy's own animations are called.
    animation: /^[A-Za-z0-9_]{1,64}$/.test(a.name) ? a.name : "",
    directory: typeof a.directory === "string" && /^\/[A-Za-z0-9_.\/-]{1,200}$/.test(a.directory)
      && a.directory.indexOf("..") < 0 ? a.directory : "",
    frames: Math.max(0, Math.min(200, Math.floor(Number(a.frames)) || 0)),
    rate: Math.max(1, Math.min(30, Math.floor(Number(a.rate)) || 2)),
    wakeEnabled: w.enabled === true,
    wakeListening: w.listening === true,
    wakePhrase: text(w.phrase, 60),
    wakeProblem: text(w.problem, 200),
    desktopEnabled: d.enabled === true,
    desktopAvailable: d.available === true,
    localEnabled: !!s.local && s.local.enabled === true,
    localModel: text(s.local && s.local.model, 60),
    confirmText: text(c.text, 200),
    confirmDetail: text(c.detail, 600),
    // What the microphone hears, for the bars over the dolphin: at most 32
    // numbers from 0 to 1. And the wait before a hands-free clip is sent,
    // 1 down to 0, or -1 when it isn't counting.
    levels: Array.isArray(s.levels) ? s.levels.slice(-32).map(function(v) {
      var n = Number(v)
      return n >= 0 && n <= 1 ? n : 0
    }) : [],
    sendIn: typeof s.send_in === "number" && s.send_in >= 0 && s.send_in <= 1 ? s.send_in : -1,
    handsFree: s.hands_free === true,
    conversation: s.conversation === true,
    flipper: f.connected === true
  }
}

function frameUrl(state, index) {
  if (!state || !state.animation || !state.directory || state.frames < 1) return ""
  return "file://" + state.directory + "/" + state.animation + "/" + (index % state.frames) + ".png"
}

// One command for Wexxy's socket.
function command(name, argument) {
  return JSON.stringify({ cmd: String(name), text: argument === undefined ? "" : String(argument) }) + "\n"
}
