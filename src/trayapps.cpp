#include "trayapps.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTemporaryFile>

namespace {

// The same names the card accepts.
bool validName(const QString &name) {
    static const QRegularExpression pattern("^[a-z0-9][a-z0-9_-]{0,47}$");
    return pattern.match(name).hasMatch();
}

bool fail(QString *error, const QString &why) {
    if (error)
        *error = why;
    return false;
}

// TITLE = "..." near the top, for the list; the file name where there is none.
QString titleOf(const QString &path, const QString &fallback) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return fallback;
    static const QRegularExpression title("^TITLE\\s*=\\s*([\"'])(.{1,64}?)\\1\\s*(#.*)?$",
                                          QRegularExpression::MultilineOption);
    const auto match = title.match(QString::fromUtf8(file.read(4000)));
    return match.hasMatch() ? match.captured(2) : fallback;
}

} // namespace

QString TrayApps::runnerPath() {
    return QDir::homePath() + "/.config/omarchy/plugins/snappy.sandbox/runner.py";
}

QString TrayApps::libraryPath() {
    return QDir::homePath() + "/.config/omarchy/plugins/snappy.sandbox/lib/sandbox.py";
}

bool TrayApps::available() {
    return QFileInfo(runnerPath()).isFile();
}

QString TrayApps::guide() {
    return QStringLiteral(
        "An app is one Python 3 file. The tab draws its FIELDS as a form, and shows what run() returns under "
        "it: a picture, an answer, or both. Metadata first, as plain literals (the tab reads them without "
        "running the file), then the code. A whole app:\n\n"
        "TITLE = \"Name wheel\"\n"
        "DESCRIPTION = \"Spin to pick a name at random.\"\n"
        "LIVE = False\n"
        "FIELDS = [\n"
        "    {\"key\": \"names\", \"label\": \"Names\", \"type\": \"text\", \"default\": \"Ann, Bo, Cy, Di, Ed\"},\n"
        "]\n"
        "\n"
        "import math\n"
        "import random\n"
        "from sandbox import Canvas\n"
        "\n"
        "COLORS = [\"accent\", \"blue\", \"orange\", \"green\", \"purple\", \"yellow\", \"cyan\", \"red\", \"pink\"]\n"
        "\n"
        "\n"
        "def run(names):\n"
        "    pool = [n.strip() for n in names.split(\",\") if n.strip()][:24]\n"
        "    if len(pool) < 2:\n"
        "        return None\n"
        "    winner = random.randrange(len(pool))\n"
        "    sweep = 360 / len(pool)\n"
        "    turn = -(winner + 0.5) * sweep      # turns the winner's slice to the pointer at the top\n"
        "    c = Canvas(200, 210)\n"
        "    spin = dict(begin=-1080, dur=2.5, ease=\"out\", origin=(100, 110))   # spins three turns into place\n"
        "    for i, name in enumerate(pool):\n"
        "        a = turn + i * sweep\n"
        "        c.wedge(100, 110, 95, a, a + sweep, fill=COLORS[i % len(COLORS)], stroke=\"bg\", width=1) \\\n"
        "            .animate(\"rotate\", 0, **spin)\n"
        "        mid = math.radians(a + sweep / 2)\n"
        "        c.text(100 + 60 * math.sin(mid), 110 - 60 * math.cos(mid), name[:10], size=9, color=\"bg\",\n"
        "               align=\"center\", bold=i == winner).animate(\"rotate\", 0, **spin)\n"
        "    c.circle(100, 110, 8, fill=\"bg\")\n"
        "    c.polygon([(92, 2), (108, 2), (100, 18)], fill=\"fg\")\n"
        "    return c, pool[winner]\n"
        "\n"
        "Fields and run():\n"
        "- Field types are text (a str, one line), number (an int or float, or None while the box is empty), "
        "choice (\"options\": [...]; the chosen option, a str) and toggle (a bool). text and number take a "
        "\"placeholder\". At most 12 fields. run() gets one keyword argument per field, named by its key, so "
        "its parameters must be exactly the keys.\n"
        "- Give fields a \"default\" that shows the app off, so it has something to show the moment it opens; "
        "your app is tried once with the defaults before the user is asked, and an error there comes back "
        "to you to fix.\n"
        "- LIVE = True runs again on every keystroke: right for converters, calculators and charts, where the "
        "answer follows the typing; it must be quick and have no side effects. LIVE = False gives a Run "
        "button: right for anything random (each press is a new spin), slow, or that changes something.\n"
        "- The answer: a str or number is shown large; a dict is shown as label and value rows, each copied "
        "with a click; a list is shown as lines; None shows nothing (use it for empty input). Return "
        "(canvas, answer) to put a picture above any of those, or the canvas alone. Anything printed is shown "
        "small underneath. Raise ValueError(\"what is wrong\") for bad input; the message is shown in red.\n\n"
        "Drawing (from sandbox import Canvas, plot, bars, pie). Prefer a picture whenever the thing can be "
        "seen: a wheel, dice faces, a gauge or progress ring, a clock, a board, a chart, a color swatch. It is "
        "what makes an app fun to use.\n"
        "- Canvas(width, height) is in its own units and is scaled to the tray's width, so about 200 to 300 "
        "wide works well; x grows right and y down from the top-left corner. Later shapes cover earlier ones.\n"
        "- c.rect(x, y, w, h, radius=0), c.circle(cx, cy, r), c.ellipse(x, y, w, h), c.polygon(points) and "
        "c.wedge(cx, cy, r, start, end) each take fill=, stroke= and width= (the stroke's width); with "
        "neither they are filled in the text color. c.line(x1, y1, x2, y2), c.polyline(points) and "
        "c.arc(cx, cy, r, start, end) take stroke= and width= only. points is a list of (x, y). Angles are in "
        "degrees, clockwise from 12 o'clock.\n"
        "- c.text(x, y, s, size=12, color=\"fg\", align=\"left\", bold=False): y is the middle of the text, "
        "align is left, center or right of x, and its color is color=, not fill=.\n"
        "- c.pixels(grid, x=0, y=0, cell=1) draws a list of rows of colors as square cells (None is "
        "see-through): pixel art, heat maps, mazes, game boards. c.background(color) fills the canvas.\n"
        "- Colors: the theme names \"fg\", \"muted\", \"accent\", \"urgent\" and \"bg\" follow the user's desktop "
        "theme, so use them for text, outlines and highlights; also \"red\", \"orange\", \"yellow\", \"green\", "
        "\"cyan\", \"blue\", \"purple\", \"pink\", \"white\", \"black\", \"gray\", \"#rrggbb\", \"#rrggbbaa\", or an "
        "(r, g, b) or (r, g, b, a) tuple with a from 0 to 1. Leave the background alone unless the picture "
        "needs one; the tray's own shows through.\n"
        "- Ready-made charts, each returning a Canvas: plot(f, g, x0=-5, x1=5) for functions of x, "
        "plot([3, 1, 4]) for a list of y values or of (x, y) points (several series at once; title=, width=, "
        "height=); bars({\"label\": value}, title=) and pie({\"label\": value}, title=).\n"
        "- There is no clicking on a picture. Limits: 4000 shapes, 20000 points, 25600 pixels in at most 256 "
        "colors, and 4000 animations.\n\n"
        "Animation. Make things move whenever it adds to the fun (a wheel that spins to its winner, dice that "
        "tumble and land, a gauge that sweeps up, a bouncing ball, a clock). Two ways, which mix:\n"
        "- Tweens, like CSS transitions: chain .animate(prop, to, dur=1, ease=\"in-out\", delay=0, repeat=1, "
        "alternate=False, begin=None, origin=None) right after a shape, and the card plays it smoothly with no "
        "Python running. Use them for anything that eases into place or loops. Any shape can animate "
        "opacity, dx and dy (a shift), rotate (degrees), scale, fill, stroke and width (its stroke); and its "
        "own numbers: x, y, w, h and radius (rect), cx, cy and radius (circle), cx, cy, radius, start and end "
        "(wedge and arc), x, y and size (text). Colors tween too. ease is linear, in, out, in-out, back "
        "(overshoots), bounce or elastic; repeat is a count or \"forever\"; alternate plays every other round "
        "backwards; rotate and scale turn about the shape's middle, or about origin=(x, y) (a moon orbiting a "
        "planet, a wheel's wedges about its hub). begin is where it starts: by default the shape's own value "
        "or where the last .animate() of that prop left off, so chained ones with delays are keyframes: "
        "c.circle(50, 80, 8).animate(\"dy\", -30, dur=0.4).animate(\"dy\", 0, dur=0.6, delay=0.4, "
        "ease=\"bounce\"). To have something arrive at where it is drawn, give begin= and animate to the "
        "resting value, as the wheel above does with rotate from -1080 to 0, or opacity from begin=0 to 1 for "
        "a fade-in. Canvas(w, h, loop=N) restarts every tween together every N seconds, so a timeline "
        "repeats as one. Tweens play from the start on each run, so with LIVE = False each press of Run is a "
        "fresh spin.\n"
        "- Frames, for what Python has to work out each step (a simulation, a game of life, a ticking clock, "
        "a random walk): make run() a generator and yield each frame (a Canvas, or anything run() may "
        "return), with FPS = 30 (1 to 60) among the metadata. For example:\n"
        "    def run(speed):\n"
        "        t = 0.0\n"
        "        while True:\n"
        "            c = Canvas(300, 100)\n"
        "            c.polyline([(x, 50 + 30 * math.sin(x / 20 + t)) for x in range(0, 301, 3)], "
        "stroke=\"accent\", width=2)\n"
        "            yield c\n"
        "            t += speed / FPS\n"
        "  It plays until the generator ends, a field changes (it starts over with the new values), the user "
        "clicks Stop, or the tray closes (it starts again when it opens). A frame app runs for as long as it "
        "plays, but each frame must be quick: one taking over 10 seconds stops it. Keep state between "
        "frames in local variables. sandbox also has ease(name, t) and lerp(a, b, t), matching the tweens. "
        "Tweens inside frames keep their clock across frames. Prefer tweens when the motion is known up "
        "front; they are smoother and cost nothing.\n\n"
        "The rest:\n"
        "- There is no window and no input(): no tkinter, pygame, turtle or curses. Everything comes in "
        "through FIELDS and goes out through what run() returns.\n"
        "- Every run is a fresh python3 with a 10 second limit (a frame app: 10 seconds a frame), so nothing "
        "in memory lasts from one run to the next. To keep state "
        "(a history, the names not yet picked, a score), read and write a JSON file at "
        "os.path.expanduser(\"~/.local/state/omarchy/snappy.sandbox.<app name>.json\"), and give the app a "
        "toggle or choice to reset it.\n"
        "- Use the standard library and sandbox only, unless the user says a package is installed. ICON is "
        "optional, a single Nerd Font glyph; leave it out when unsure.\n"
        "- Apps run as the user, with their files and network. Write only what was asked for: nothing that "
        "deletes, sends data anywhere, or reaches outside its purpose.");
}

QString TrayApps::trialCommand() {
    // The runner, its drawing library and the app are laid out as the
    // plugin has them, the app is run once with its fields' defaults, and
    // only how it went is printed: a picture can be megabytes. An app that
    // plays frames may never end, so a few frames are enough; the runner
    // stops when the reader does.
    return QStringLiteral(
        "rm -rf .tray; mkdir -p .tray/lib .tray/apps .local/state/omarchy && "
        "mv trayapp_runner.py .tray/runner.py && mv trayapp_lib.py .tray/lib/sandbox.py && "
        "mv trayapp_trial.py .tray/apps/trial.py && "
        "python3 -B .tray/runner.py run .tray/apps trial '{}' 2>&1 | python3 -c '\n"
        "import json, sys\n"
        "seen, r, frames, tweens = [], None, 0, False\n"
        "for line in sys.stdin:\n"
        "    seen = (seen + [line.strip()])[-3:]\n"
        "    try:\n"
        "        row = json.loads(line)\n"
        "    except Exception:\n"
        "        continue\n"
        "    if not isinstance(row, dict) or \"ok\" not in row:\n"
        "        continue\n"
        "    r = row\n"
        "    if row.get(\"ok\") is not True:\n"
        "        break\n"
        "    canvas = (row.get(\"result\") or {}).get(\"canvas\") or {}\n"
        "    tweens = tweens or any(isinstance(op, dict) and op.get(\"anim\") for op in canvas.get(\"ops\", []))\n"
        "    if \"frame\" in row:\n"
        "        frames += 1\n"
        "        if frames >= 3:\n"
        "            break\n"
        "if r is None:\n"
        "    r = {\"ok\": False, \"error\": \" \".join(seen)[:400] or \"no answer\"}\n"
        "res = r.get(\"result\") or {}\n"
        "print(\"TRIAL \" + json.dumps({\"ok\": r.get(\"ok\") is True, \"error\": str(r.get(\"error\", \"\"))[:400],\n"
        "      \"kind\": res.get(\"kind\", \"none\"), \"picture\": bool(res.get(\"canvas\")), \"ms\": r.get(\"ms\", 0),\n"
        "      \"frames\": frames, \"tweens\": tweens}), flush=True)\n"
        "'; rm -rf .tray .local/state/omarchy/snappy.sandbox.*");
}

QJsonObject TrayApps::trialResult(const QJsonObject &ran) {
    const QString output = ran.value("output").toString();
    const int at = output.lastIndexOf("TRIAL {");
    const QJsonObject trial = at < 0 ? QJsonObject()
        : QJsonDocument::fromJson(output.mid(at + 6).trimmed().toUtf8()).object();
    // A trial that couldn't be held says nothing about the app.
    if (trial.isEmpty() && !ran.value("timed_out").toBool())
        return {{"ok", true}, {"showed", "the trial run couldn't be held"}};
    if (trial.value("ok").toBool()) {
        const QString kind = trial.value("kind").toString();
        const QString answer = kind == "rows" ? "rows" : kind == "lines" ? "lines" : kind == "text" ? "an answer" : "";
        const bool picture = trial.value("picture").toBool();
        const bool frames = trial.value("frames").toInt() > 0;
        const QString drawn = !picture ? QString()
            : frames ? QString("frames of a picture")
            : trial.value("tweens").toBool() ? QString("an animated picture")
            : QString("a picture");
        return {{"ok", true},
                {"showed", picture && !answer.isEmpty() ? drawn + " and " + answer
                         : picture ? drawn
                         : frames && !answer.isEmpty() ? "frames of " + answer
                         : !answer.isEmpty() ? answer
                         : QString("nothing: with its default field values the app shows nothing until the user "
                                   "types something")}};
    }
    const QString why = ran.value("timed_out").toBool() ? QString("it was still running after 15 seconds")
                                                        : trial.value("error").toString();
    return {{"ok", false},
            {"error", "The app was tried once with its default field values and failed: " + why + ". Fix it and "
                      "write it again. The trial has no network and none of the user's files; only if that is "
                      "the whole reason it failed, write it again with untested set to true."}};
}

QJsonArray TrayApps::list(const QString &directory) {
    QJsonArray apps;
    const QDir dir(directory);
    for (const QString &file : dir.entryList({"*.py"}, QDir::Files, QDir::Name)) {
        const QString name = file.chopped(3);
        if (name.startsWith('_') || apps.size() >= MaxApps)
            continue;
        apps << QJsonObject{{"name", name}, {"title", titleOf(dir.filePath(file), name)}};
    }
    return apps;
}

QString TrayApps::read(const QString &directory, const QString &name, QString *error) {
    const QString path = directory + "/" + name + ".py";
    QFile file(path);
    // Only a file of that name in the folder itself, never a path.
    if (name.contains('/') || name.startsWith('.') || !file.open(QIODevice::ReadOnly)) {
        fail(error, "There is no app called " + name.left(60) + ". Call tray_apps without a name for the list.");
        return {};
    }
    const QString code = QString::fromUtf8(file.read(MaxCode * 4));
    return code.isNull() ? QString("") : code;
}

QJsonObject TrayApps::prepare(const QString &directory, const QJsonObject &input, QString *error, const QString &runner) {
    const QString name = input.value("name").toString().trimmed();
    QString code = input.value("code").toString();
    if (!validName(name)) {
        fail(error, "The name is the file's name without .py: lower-case letters, digits, - and _, starting with "
                    "a letter or digit, at most 48 characters. For example name-picker.");
        return {};
    }
    if (code.trimmed().isEmpty()) {
        fail(error, "There is no code.");
        return {};
    }
    if (code.size() > MaxCode) {
        fail(error, QString("An app is at most %1 characters; make it smaller.").arg(MaxCode));
        return {};
    }
    if (!code.endsWith('\n'))
        code += '\n';
    const bool creates = !QFileInfo::exists(directory + "/" + name + ".py");
    if (creates && list(directory).size() >= MaxApps) {
        fail(error, QString("The Sandbox tab already has %1 apps. Tell the user, so they can delete some.").arg(MaxApps));
        return {};
    }

    // The runner reads the file as the card would, running none of it.
    QTemporaryFile candidate(QDir::tempPath() + "/wexxy-tray-app-XXXXXX.py");
    if (!candidate.open() || candidate.write(code.toUtf8()) < 0) {
        fail(error, "The app couldn't be checked.");
        return {};
    }
    candidate.close();
    QProcess python;
    python.start("python3", {"-B", runner, "check", candidate.fileName()});
    if (!python.waitForFinished(8000)) {
        python.kill();
        python.waitForFinished(500);
        fail(error, "The app couldn't be checked: python3 or the Sandbox plugin isn't answering.");
        return {};
    }
    const QJsonObject checked = QJsonDocument::fromJson(python.readAllStandardOutput().trimmed()).object();
    if (!checked.value("ok").toBool()) {
        const QString why = checked.value("error").toString();
        fail(error, why.isEmpty() ? QString("The app couldn't be checked: the Sandbox plugin's runner gave no answer.")
                                  : "That wouldn't work as an app: " + why + ". Fix it and write it again.");
        return {};
    }
    return {{"name", name}, {"title", checked.value("title").toString(name)}, {"code", code}, {"creates", creates},
            {"live", checked.value("live").toBool()}};
}

bool TrayApps::write(const QString &directory, const QJsonObject &prepared, QString *error) {
    const QString name = prepared.value("name").toString();
    if (!validName(name) || !QDir().mkpath(directory))
        return fail(error, "The apps folder couldn't be made.");
    QSaveFile file(directory + "/" + name + ".py");
    if (!file.open(QIODevice::WriteOnly) || file.write(prepared.value("code").toString().toUtf8()) < 0 || !file.commit())
        return fail(error, "The app couldn't be written.");
    return true;
}

void TrayApps::reveal(const QString &statePath, const QString &name) {
    QDir().mkpath(QFileInfo(statePath).absolutePath());
    QFile file(statePath);
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        file.write(QString("%1\nopen\n%2\n").arg(name).arg(QDateTime::currentMSecsSinceEpoch()).toUtf8());
}
