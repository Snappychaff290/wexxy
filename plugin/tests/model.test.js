// Run: node tests/model.test.js
const fs = require("fs"), path = require("path"), assert = require("assert")
const src = fs.readFileSync(path.join(__dirname, "..", "Model.js"), "utf8").replace(".pragma library", "")
const M = new Function(src + "; return {parseState, frameUrl, command}")()

const good = JSON.stringify({ state: {
  mood: "excited", label: "", heard: "what is this tag", line: "Ooh, an EM4100!", revealed: 4,
  mic: "idle", busy: false, notice: "",
  animation: { name: "L1_Furippa1_128x64", directory: "/home/me/.cache/wexxy/dolphin", frames: 19, rate: 2 },
  wake: { enabled: true, listening: true, phrase: "hey wexbide", problem: "" },
  desktop: { enabled: true, available: true },
  local: { enabled: true, url: "http://box:11434", model: "gemma4:26b" },
  confirm: { text: "Copy 5 characters to your clipboard?", detail: "hello" },
  flipper: { connected: true },
  levels: [0, 0.25, 1, 7, "loud"], send_in: 0.5, hands_free: true, conversation: true
} })
const s = M.parseState(good)
// Levels outside 0 to 1, or not numbers, draw as silence.
assert.deepStrictEqual(s.levels, [0, 0.25, 1, 0, 0])
assert.strictEqual(s.sendIn, 0.5)
assert.ok(s.handsFree && s.conversation)
assert.strictEqual(s.mood, "excited")
assert.strictEqual(s.revealed, 4)
assert.strictEqual(s.frames, 19)
assert.ok(s.wakeListening && s.flipper)
assert.ok(s.desktopEnabled && s.desktopAvailable)
assert.ok(s.localEnabled)
assert.strictEqual(s.localModel, "gemma4:26b")
assert.strictEqual(s.confirmDetail, "hello")
assert.strictEqual(M.frameUrl(s, 20), "file:///home/me/.cache/wexxy/dolphin/L1_Furippa1_128x64/1.png")

// Not state at all.
assert.strictEqual(M.parseState("nonsense"), null)
assert.strictEqual(M.parseState('{"ok":true}'), null)
assert.strictEqual(M.parseState('{"state":"<img src=x>"}'), null)

// Hostile or broken values fall back to safe ones.
const bad = M.parseState(JSON.stringify({ state: {
  mood: "<img src=https://example.invalid/t>", mic: 7, line: "x".repeat(5000), revealed: 99999,
  animation: { name: "../../etc/passwd", directory: "/tmp/../etc", frames: 1e9, rate: -3 },
  wake: "yes", flipper: null
} }))
assert.strictEqual(bad.mood, "idle")
assert.strictEqual(bad.mic, "idle")
assert.strictEqual(bad.line.length, 400)
assert.strictEqual(bad.revealed, 400)
assert.strictEqual(bad.animation, "")
assert.strictEqual(bad.directory, "")
assert.strictEqual(bad.frames, 200)
assert.strictEqual(bad.rate, 1)
assert.strictEqual(bad.wakeEnabled, false)
assert.strictEqual(bad.desktopEnabled, false)
assert.strictEqual(bad.localEnabled, false)
assert.strictEqual(bad.confirmText, "")
assert.strictEqual(M.frameUrl(bad, 0), "")
assert.strictEqual(M.frameUrl(null, 0), "")

assert.strictEqual(M.command("listen"), '{"cmd":"listen","text":""}\n')
assert.strictEqual(M.command("wake", "toggle"), '{"cmd":"wake","text":"toggle"}\n')

console.log("ok")
