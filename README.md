# Wexxy

![Wexxy explaining an EM4100 tag](screenshot.png)

A voice AI dolphin for Omarchy. Hold Space and talk; it chirps back like the
Flipper's piezo speaker, types its answer in a speech bubble, and shows the
detail as cards. Plug in a Flipper Zero and its screen is mirrored in the
window, the chirps come out of the Flipper itself, and the dolphin can read a
125 kHz RFID tag or an infrared remote and explain what it found at three
levels: basics, bytes, protocol.

## What it does today

- **Talks.** Push-to-talk through Superwhisper (hold Space, or click the mic
  button), or type. Replies come from Claude (`claude-opus-5-5` unless
  `WEXXY_MODEL` says otherwise), always through one `respond` tool call: a
  mood, a short line, and up to four cards.
- **Keeps the conversation going.** After a question you asked by voice,
  the microphone opens again while he answers: talk over him and he stops
  mid-chirp and listens, with your first words already in the clip. When he
  has finished it stays open four seconds for a follow-up, and closes if you
  say nothing. He tells your voice from his own chirps by listening only
  below 350 Hz, where the chirps have nothing. A typed question never opens
  the microphone. `C`, or `wexxy conversation on|off`, switches this off.
- **Shows what he hears.** While a clip is recorded, the top of his screen
  (and of the bar panel's) is a running meter of the microphone. Hands-free,
  a line under it runs out over the 1.8 seconds of quiet he waits before
  sending, so you can see a pause about to end the clip.
- **Thinks locally, if you flip the switch.** `L`, the Brain button in the
  bar panel, or `wexxy local on|off` moves him from Claude to a model on your
  own Ollama server (its Anthropic-compatible `/v1/messages`), with the same
  tools. Nothing goes to Claude then and no API key is needed. Web search
  still works: Wexxy fetches the results himself (see "Looks things up").
  `wexxy local model NAME` and `wexxy local url URL` choose the
  model and server (defaults: `gemma4:26b` at `http://localhost:11434`,
  or `WEXXY_LOCAL_MODEL` and `WEXXY_LOCAL_URL`). Switching starts the
  conversation over with a short recap. Local models stray from the reply
  format more than Claude does, so in this mode an off-list mood, an
  over-long line or a plain-text answer is mended rather than failed, and a
  model that can't see pictures is told so instead of being sent one. Pick a
  model with tools and vision; the connection is plain HTTP unless your URL
  says otherwise.
- **Shows the real dolphin.** Each mood plays one of the Flipper's own dolphin
  animations on a 128x64 screen lit in the theme accent.
- **Chirps.** One square-wave blip per syllable, pitched by a stable hash so a
  word always sounds the same. With a Flipper connected whose firmware has the
  `buzzer` command, the blips play on the Flipper's speaker; `F` switches
  between that and the computer.
- **Mirrors the Flipper.** The Flipper's screen streams into the window over
  its RPC protocol whenever the port is idle. The port speaks either RPC or
  the text CLI, so the mirror pauses while the dolphin chirps through the
  Flipper or a read runs, and resumes afterwards.
- **Reads the Flipper.** Asks the Flipper's own `help` which commands it has
  and offers only matching tools: `flipper_status`, `rfid_read`, `nfc_read`,
  `ir_receive`. `nfc_read` needs firmware with the NFC shell (`nfc`, then
  `dump`): the Flipper saves what it read as a `.nfc` file, Wexxy reads that
  back and removes it. It looks for ISO 14443-A cards first (Mifare, NTAG,
  DESFire, bank cards), then ISO 15693, 14443-B and FeliCa; those last three
  are read from the standards and haven't been tried on real cards.
  `identify_card` is for a card of unknown kind: NFC first, then 125 kHz.
  While any of these waits for a tag, card or remote the Flipper's LED is
  blue, and it flashes green when it caught one. Its screen says what is
  wanted ("Hold a card to my back") just before, and what came of it just
  after; the port can't draw and capture at once, so not during.
- **Draws the signal.** A `signal` card is drawn from the capture itself:
  an EM4100 tag's 64-bit frame as a Manchester-coded trace with the parity
  bits picked out, an infrared press as its marks and spaces with each part
  named, and a sub-GHz listen as packets per frequency. The infrared trace
  is rebuilt from the decoded address and command at the protocol's standard
  timing (NEC, NECext, Samsung32 and the SIRC family), and says so; it is
  not the recorded timing.
- **Speaks up on his own, a little.** He says so when the Flipper is plugged
  in or goes away, and when its battery is at 15% or less, as long as he
  isn't in the middle of something; aloud with the window open, silently in
  the bar panel otherwise. A tag he has read before gets a word the moment
  it is read ("That's your gym fob again!"), ahead of the full answer. These
  lines are his own, made here; nothing is sent to a model for them, and he
  still only reads a tag when asked.
- **Helps with code, in one folder you give him.** `wexxy project PATH`
  hands him a project; until then he can't see any of your files, and he
  has no tool to set the folder himself. Inside it he can list, read and
  search (`project_files`, `project_read`, `project_search`). Git's own
  folder and files that usually hold secrets (`.env`, keys, `.npmrc`) are
  never read or written, and a symlink that leads outside is refused. What
  he reads is sent to the model with your question. `wexxy project off`
  takes the folder away again.
- **Changes a file only after you have seen the diff.** `project_edit`
  replaces one exact piece of text, or creates a file. The window shows the
  lines going out and coming in and waits for Enter or `N`; there is no
  "always" for edits. If the file changed while you were deciding, nothing
  is written. Every change made in a turn comes back as a diff card with
  the answer.
- **Runs your tests, and nothing else.** `wexxy project allow "bin/test"`
  puts one exact command on the project's list (at most 12), and
  `project_run` runs only those, in the project folder, without Wexxy's own
  environment (so no API key). These run as you, outside the sandbox; that
  is why only you can add to the list. The list empties when the project
  changes.
- **Knows what your terminal is doing.** `read_terminal` reports the folder
  and the running command of the terminal you used last, read from `/proc`.
  It gets the text on screen only when that terminal runs tmux; foot,
  Alacritty and the like have no way to hand it over, so he falls back to a
  picture of the window. For plain text from any terminal, pipe it:
  `make 2>&1 | wexxy ask why did this fail`.
- **Says how a tag stands as security.** Every read comes with an
  assessment from a fixed table in the app: EM4100 and other 125 kHz tags
  (no authentication), Mifare Classic (broken cipher), Ultralight and NTAG,
  DESFire, ISO 15693, infrared, and fixed-code versus rolling-code sub-GHz
  remotes. It describes the technology, not how one system is set up.
- **Compares two captures.** `capture_compare` and the `compare` card put
  two captures side by side, field by field, with the bits that differ
  counted when both carry bytes of the same length: the same fob read
  twice, or two presses of one remote.
- **Keeps the real infrared timing, when asked.** `ir_receive` with `raw`
  records a press as its marks and spaces, and a signal the Flipper can't
  decode arrives that way too. The signal card then draws what was
  received. Raw sub-GHz is not recorded.
- **Writes the report.** `write_report` saves a findings report as Markdown
  in `~/Documents/Wexxy reports`. The wording is the model's; the evidence
  line under each finding, the note on the technology and the table of
  captures are filled in from the library.
- **Watches for tags.** `T`, `wexxy watch on|off`, or asking him, sets the
  Flipper reading on its own. Each tag or card held to it is saved and
  announced with its cards, from the app's own facts and with no model
  call; one left lying on the Flipper is announced once. A question pauses
  the watch and it resumes after the answer.
- **Listens on sub-GHz.** `subghz_listen` tunes the Flipper's radio to one
  frequency, or to 315, 433.92, 868.35 and 915 MHz in turn, and reports the
  remotes and sensors it could decode. It only listens.
- **Knows your saved files.** `survey_files` reads a whole folder of the SD
  card and says what each file is, so "which of my saved remotes are NEC?"
  has an answer. A pulled BadUSB script comes with its text, and he explains
  what it would type and do; he can't run it.
- **Acts as a tag you saved.** `emulate_saved` has the Flipper emulate a
  `.rfid` key from `/ext/lfrfid` or a `.nfc` card from `/ext/nfc` for a few
  seconds, for your own reader. He asks first, every time, unless you tell
  him always.
- **Remembers.** Ask him to remember something and it is kept as a short
  note (`~/.local/share/wexxy/notes.json`, at most 40) that he sees at the
  start of every turn. Captures can be named ("call that one my gym fob"),
  and a tag read again is recognised as the one from before.
- **Writes on your notepad.** When he has something for you to remember,
  or you ask him to note something down, `jot` adds a line to the Notes
  card in the Omarchy side tray (the `snappy.notes` plugin, kept in
  `~/.local/state/omarchy/snappy.notes.txt`). He can only add; he never
  reads or changes the rest.
- **Makes you little apps.** "Create a random name picker" or "make me a
  tip splitter": `tray_app_write` writes a small Python app into the
  Sandbox tab of the Omarchy side tray (the `snappy.sandbox` plugin; one
  file each in `~/.config/omarchy/sandbox`), and the tray opens on it. An
  app is a form with a picture and an answer under it, not a window: he
  knows the tab's drawing library (`sandbox.Canvas`, `plot`, `bars`,
  `pie`), so a picker comes as a wheel turned to its winner and a budget
  as a chart. Before you are asked, it is checked and then tried once
  with its default values inside his walled-off sandbox, so mistakes go
  back to him, not to you. You say yes before it is written, and from
  then on it is yours: minimize it to keep for later, or delete it, with
  the buttons in the tab. `tray_apps` lets him read one back to change
  it. These apps run as you when you use them, not in his sandbox.
- **Plays your music.** "Play Bohemian Rhapsody" or "put on my liked songs,
  shuffled": `spotify_search` finds it and `spotify_play` starts it in the
  Spotify app on your desktop, then the side tray slides out on its Audio
  tab. `spotify_queue` adds a song after the current one, and
  `spotify_control` pauses, skips, sets the volume and says what is
  playing. All of it goes through the Spotify browser in the `snappy.visualizer`
  plugin (its `spotify.sh` and the `spotify_player` daemon's login); pause
  and skip go to the Spotify app over MPRIS. The tools are offered only
  when that script and `spotify_player` are installed, and playing needs
  Spotify Premium and the Spotify app open.
- **Looks things up.** With web search on (`wexxy web on|off`), Claude's
  servers run up to three searches a turn for him and read up to three of
  the pages. The search words and page addresses leave this machine with
  the question; nothing else does. On a local model he does both himself:
  searches go to DuckDuckGo's keyless HTML page (or `WEXXY_SEARCH_URL`),
  six results each as titles, addresses and snippets, and `web_fetch` reads
  a page as plain text, 6000 characters at a time, menus and scripts left
  out. PDFs are turned into text inside his sandbox and stay in `/work`
  for him to search. He can only fetch an address from his search results
  or one you typed, never one he made up or found inside a page, and never
  anything on this computer or your own network. No cookies go along.
- **Hears your other plugins.** He follows the shared event bus,
  `~/.local/state/omarchy/snappy.events.jsonl`, which your Omarchy plugins
  and scripts post to with `snappy-event` (in `~/Work/snappy-events`). He
  says an alert out loud, shows a notice in his bubble without a sound, and
  keeps the rest for `recent_events` ("did my build pass?"). `snappy-event
  run -- make` posts whether a long command passed or failed. An alert
  doesn't need the window open: he says it aloud anyway and a bubble
  slides out under his bar icon for a few seconds, without taking the
  keyboard (click it for the full panel). He posts to
  the bus too: the Flipper coming and going, its battery running low, and
  each capture. He says an event's line as written; the model sees events
  only as data. `wexxy events off` switches all of it off.
- **Starts talking sooner.** Replies stream, so he says his line while the
  cards are still arriving.
- **Drives the Flipper.** Ask him to pull something up and he does it the way
  you would by hand: `list_apps` finds the app (built-in or installed on the
  SD card), `open_app` and `close_app` start and leave it, `press_buttons`
  works the six buttons, and `look_at_screen` hands him the mirrored screen
  as a picture so he can see where he is. "Pull up the ESP32 camera feed" is
  a list, an open, and a few looks and presses.
- **Sends infrared.** `ir_send` transmits one signal, given as protocol,
  address and command or picked by name from a remote saved on the SD card.
  `ir_universal` runs the Flipper's universal remote library (TV, audio, AC,
  projector) for one function, such as power.
- **Reads the SD card.** `list_files` and `pull_file` browse and copy saved
  files (up to 256 KB) from `/ext`. The folders holding U2F keys, TOTP seeds,
  and the internal-storage mirror are refused.
- **Listens for Wi-Fi.** With the Mayhem board (Marauder firmware) on the
  Flipper, `wifi_scan` lists the access points broadcasting nearby — and
  flags a name carried by more than one BSSID, the shape of an evil twin
  standing up against a network. `wifi_deauth_watch` reports whether
  deauthentication frames are in the air and which BSSIDs they name most, so
  you can see whether your own network is the one being knocked off. Both
  only listen. To drive the board, Wexxy writes one small script to
  `/ext/apps_data/wexxy/wifi.js` on the SD card and runs it with the
  firmware's `js` command.
- **Joins your own Wi-Fi.** `wexxy wifi list`, `wexxy wifi status` and
  `wexxy wifi connect SSID [PASSWORD]` drive this machine's own radio through
  NetworkManager (`nmcli`) so you can get onto a network to test it. This is
  a human-run command only; the dolphin has no tool that joins a network, so
  it can't put the machine on one by itself.
- **Helps with what's on your screen.** Ask "what's this error?", "which
  windows do I have open?" or "tighten up the paragraph I selected" and he
  can look: `list_windows` lists the open windows (Hyprland), `look_at_desktop`
  takes a picture of the focused screen or of one window (`grim`), and
  `read_selection` reads the text you highlighted or copied (`wl-paste`).
  Suggestions come back as a note card you can copy with `Y`. Ask about
  "this part" and he has you drag a box around it. He looks only during a
  question you asked, never in the background, and every look is listed in
  the "Commands he ran" card. A picture or selection he takes is sent to
  Claude with your question, and stays in that conversation until it rolls
  over, so mind what is showing when you ask. `D`, the Desktop switch in
  the bar panel, or `wexxy desktop off` takes these tools away entirely.
- **Does things on your desktop, after asking.** `copy_text` puts text on
  the clipboard, `type_text` types into a window, `manage_window` and
  `switch_workspace` focus, close and move windows, and `open_on_desktop`
  opens a link, a file in your home folder, or an app. Each one stops and
  asks first: the window and the bar panel show what he wants to do and
  with what text, and you answer Enter (yes), `A` (always, for that kind of
  action), `N` or Esc (no), say "yes" or "no", or run `wexxy confirm yes`.
  No answer in 90 seconds is a no. `wexxy confirm reset` makes him ask
  again for everything.
- **Carries a request through.** "Open a terminal in my wexxy folder, start
  Claude Code and tell it to add a dark mode" is one turn. He shows the
  whole plan once (`plan_steps`), and after one yes he does every step in
  order without stopping: tool calls run one after another, never all at
  once. `open_terminal` opens your terminal in a folder (a path, or just a
  folder's name) with a command running, such as `claude '…'`, and `wait`
  gives a new app a moment before he types into it. "Always" on a plan
  stops him asking about plans at all. File edits in a project he opened
  are still shown one by one.
- **Sets reminders.** `set_reminder` and `list_reminders` use Omarchy's own
  reminders ("remind me in 20 minutes to check the oven").
- **Works things out in a sandbox.** `run_command` runs shell commands under
  bubblewrap: read-only system, one scratch folder (`~/.cache/wexxy/sandbox`,
  emptied each start), no network, no home directory, none of Wexxy's
  environment. Pulled files and captures are copied in. Every command he runs
  is shown in a "Commands he ran" card, and so is everything he does to the
  Flipper: each app opened, button pressed, and signal sent.
- **Keeps captures.** Every read is saved to
  `~/.local/share/wexxy/captures.db`. Bits and hex cards are drawn from the
  saved capture, never from text the model typed.

- **Lives on the bar.** The `snappy.wexbide` Omarchy shell plugin puts the
  dolphin in a small panel under a bar icon. A key bind or the wake word opens
  it and starts listening; it sends what you said once you stop talking.
- **Wake word, if you switch it on.** Say "hey Wexbide" or "hey dolphin". It
  is off by default; the switch is in the bar panel (or `W` in the window).

Only one program can hold the Flipper's USB port. While qFlipper is running
Wexxy leaves the Flipper to it, and takes it back when qFlipper quits.

## What it does not do

The Flipper code refuses any tool it doesn't list, and the tools are fixed
commands with checked arguments: app names, button names, and infrared
numbers are validated before a byte goes to the Flipper, and the folders
holding keys and secrets stay off limits. There is no tool that transmits
Sub-GHz, writes a tag, or sends NFC of his own making. The one thing that
does radiate besides infrared is `emulate_saved`, which only replays a tag
file you saved yourself and asks you first. Reads write one scratch file
under `/ext/apps_data/wexxy` and remove it; nothing else is written to the
SD card.

On the desktop the walls are the confirmation step and the checks behind
it: window actions only name windows Hyprland lists, links must be http(s),
files must be in your home folder, apps must be installed ones, and nothing
he writes is run as a command.

Opening apps and pressing buttons does reach whatever those apps can do, the
same as your own thumb would, so the dolphin is told to do only what was
asked, to stop and ask before confirming anything that deletes, formats or
resets, and not to jam, deauth, or break into things. That is an instruction
to the model, not a wall in the code. The walls are the ones above, and the
"Commands he ran" card showing what he did.

The Wi-Fi board is still sent two fixed listening commands and no others,
and there is no tool that joins a network. The deauth watch tells you whether
*someone else* is doing it to you; the fix is yours to set on your access
point (Protected Management Frames, 802.11w).

Tested on a Flipper running Momentum firmware (`mntm-dev`): detection, status,
the screen mirror, the buzzer, SD-card listing and pulling, and a Wi-Fi scan
through a Mayhem board. `rfid read` and `ir rx` start and stop
correctly there, but no tag or remote has been read through Wexxy yet. The
app, button, screen and infrared-send tools follow the firmware's `loader`,
`input` and `ir` commands and are tested against a fake port, not yet
against the real Flipper.

## Setup

```sh
bin/install          # builds and installs the package; Wexxy appears in the launcher
```

Wexxy reads the API key from `ANTHROPIC_API_KEY` in its environment and never
stores it. To have it set when launched from the app launcher, export it where
your session picks up its environment.

Voice uses whatever mode Superwhisper is set to, so with Superwhisper in Cloud
mode your recording goes to Superwhisper's servers. Typed questions go only to
Claude.

## The bar plugin, the key, and the wake word

```sh
wexxy plugin install     # puts snappy.wexbide on the bar
wexxy wake setup         # one-time download for the wake word (about 100 MB)
```

The plugin starts Wexxy in the background (`wexxy --background`) with the
bar. In that mode closing the window only hides it; `wexxy quit` stops it.

Bind a key to the plugin and it works whether or not Wexxy is running yet:

```lua
o.bind("SUPER + ALT + D", "Talk to Wexbide", "omarchy-shell snappy.wexbide talk")
```

The wake word runs entirely on this machine, in a small Vosk recognizer that
only knows the wake phrases, so nothing said before the phrase is turned into
text or sent anywhere. While it is on, the microphone stays open; switch it
off in the panel and the microphone is only opened by the key or the Talk
button. Expect the odd false wake-up: the recognizer is small.

## Keys

| Key | Action |
| --- | --- |
| Space (hold) | Talk; let go to send |
| / | Type a question |
| Esc | Stop the dolphin, or leave the text box |
| Tab / Shift+Tab | Next or previous card |
| ↑ ↓ | Scroll the card |
| 1 2 3 | Basics, bytes, protocol |
| Y | Copy the card as Markdown |
| M | Mute the chirps |
| F | Chirp from the Flipper or this computer |
| W | Turn the wake word on or off |
| C | Keep listening while and after he answers, or not |
| T | Watch for tags on the Flipper, or stop |
| D | Let him see your screen, or not |
| L | Think with Claude or your local model |
| Enter / A / N | Answer when he asks before acting: yes, always, no |
| ? | Show the keys |
| Q | Quit |

## From a script or a key bind

These talk to the window that is already open. Each exits 0, or 1 with the
reason on stderr.

```sh
wexxy say "what can you do right now?"
wexxy ptt start        # then `wexxy ptt stop`, or `wexxy ptt toggle`
wexxy speak "Hello there!" --mood happy
wexxy mood excited
wexxy listen           # hands-free: sends when you stop talking
wexxy wake on          # or off, toggle
wexxy desktop off      # or on, toggle: his view of your windows and screen
wexxy web off          # or on, toggle: web search
wexxy events off       # or on, toggle: the shared event bus
wexxy local on         # or off, toggle: your Ollama server instead of Claude
wexxy local model gemma4:26b
wexxy confirm yes      # or no, always, reset: answer when he asks before acting
wexxy open             # show the main window; `wexxy hide`, `wexxy quit`
wexxy status --json
wexxy tool wifi_scan '{"seconds": 6}'   # run one of his tools yourself
wexxy tool open_app '{"app": "Infrared"}'
wexxy tool list_windows                 # what he sees of the desktop
wexxy tool press_buttons '{"buttons": ["down", "ok"]}'
```

To keep the main window floating instead of tiled, add this to
`~/.config/hypr/bindings.lua`:

```lua
o.window("^wexxy$", { float = true })
```

## Development

```sh
bin/build && build/wexxy     # try it
bin/test                     # Qt Test, offscreen, no hardware or network
node plugin/tests/model.test.js   # the bar plugin's state parsing
```

The tests cover the chirp synth, the EM4100 and infrared decoding, the capture
library, the Claude tool loop against a fake API, and the Flipper session
against a fake serial port, including the screen mirror, opening apps,
pressing buttons, sending infrared, and that unlisted tools can't be called,
plus the sandbox's walls (no network, no home
directory, no API key, time and output limits).

## License

The code is MIT. Theme and translation code follows Omacut and Monologue by
David Heinemeier Hansson.

The dolphin animations in `src/dolphin` are Flipper Devices' artwork from the
official firmware, which is GPL-3.0, and they are compiled into the binary.
That is fine for personal use; replace them with original art before
publishing Wexxy. See `src/dolphin/NOTICE.md`.
