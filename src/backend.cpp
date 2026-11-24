#include "backend.h"

#include <QBuffer>
#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QGuiApplication>
#include <QImage>
#include <QLocale>
#include <QPainter>
#include <QProcess>
#include <QStandardPaths>

#include "lcd.h"
#include <QSettings>

namespace {

QJsonObject localTool(const QString &name, const QString &description, const QJsonObject &properties,
                      const QStringList &required) {
    return {{"name", name},
            {"description", description},
            {"tier", "read"},
            {"input_schema", QJsonObject{{"type", "object"},
                                         {"properties", properties},
                                         {"required", QJsonArray::fromStringList(required)}}}};
}

QVariantList rowsOf(const QJsonArray &rows) {
    QVariantList list;
    for (const auto &row : rows) {
        QStringList cells;
        for (const auto &cell : row.toArray())
            cells << cell.toString();
        list << QVariant(cells);
    }
    return list;
}

}

Backend::Backend(const QString &dataDirectory, bool hardware, QObject *parent)
    : QObject(parent),
      m_captures(dataDirectory),
      m_notes(m_captures.directory()),
      m_sandbox(dataDirectory.isEmpty() ? QString() : dataDirectory + "/sandbox"),
      m_flipper(hardware),
      m_desktop(hardware) {
    QSettings settings("wexxy", "wexxy");
    m_persist = hardware;
    m_muted = settings.value("chirp/muted", false).toBool();
    m_volume = settings.value("chirp/volume", 0.6).toDouble();
    m_flipperSpeaker = settings.value("chirp/flipper", true).toBool();
    // Tests start from the default rather than this machine's setting.
    m_desktopEnabled = !hardware || settings.value("desktop/enabled", true).toBool();
    m_webEnabled = hardware && settings.value("web/enabled", true).toBool();
    if (hardware)
        m_trusted = settings.value("confirm/always").toStringList();
    m_localModel = qEnvironmentVariable("WEXXY_LOCAL_MODEL", Brain::DefaultLocalModel);
    if (hardware) {
        m_localModel = settings.value("local/model", m_localModel).toString();
        m_brain.setLocal(settings.value("local/enabled", false).toBool(),
                         settings.value("local/url", qEnvironmentVariable("WEXXY_LOCAL_URL", Brain::DefaultLocalUrl)).toString(),
                         m_localModel);
    }
    // A question nobody answers is a no.
    m_confirmTimeout.setSingleShot(true);
    m_confirmTimeout.setInterval(90 * 1000);
    connect(&m_confirmTimeout, &QTimer::timeout, this, [this] { answerConfirm("timeout"); });

    connect(&m_flipper, &Flipper::changed, this, [this] {
        if (!m_flipper.connected() && !m_screen.isEmpty()) {
            m_screen.clear();
            emit screenChanged();
        }
        emit statusChanged();
    });
    connect(&m_flipper, &Flipper::frame, this, [this](const QByteArray &pixels) {
        if (pixels == m_screen)
            return;
        m_screen = pixels;
        emit screenChanged();
    });
    // With a Flipper plugged in, the chirps come out of its speaker. Each
    // command there costs about 50 ms on top of the tone, so the tone is
    // shortened to keep the blips on the beat.
    connect(&m_voice, &Voice::blip, this, [this](double hz, int ms) {
        if (!m_muted && flipperSpeaker())
            m_flipper.beep(hz, qMax(15, ms - 30));
    });
    connect(&m_brain, &Brain::busyChanged, this, &Backend::statusChanged);
    connect(&m_voice, &Voice::recordingChanged, this, &Backend::statusChanged);

    connect(&m_brain, &Brain::toolRequested, this, [this](const QString &id, const QString &name, const QJsonObject &input) {
        runTool(name, input, [this, id](const QJsonObject &result) { m_brain.provideToolResult(id, result); });
    });
    connect(&m_brain, &Brain::responded, this, &Backend::show);
    connect(&m_brain, &Brain::lineReady, this, [this](const QString &mood, const QString &line) {
        // He starts talking now; the cards join when they have arrived.
        m_rest.stop();
        m_spokenEarly = line;
        m_line = line;
        m_revealed = 0;
        emit lineChanged();
        emit revealedChanged();
        setMood(mood);
        m_voice.speak(m_line, m_mood, m_volume, m_muted || flipperSpeaker());
    });
    connect(&m_brain, &Brain::failed, this, [this](const QString &mood, const QString &message) {
        show({{"mood", mood}, {"line", message}});
    });

    connect(&m_voice, &Voice::revealed, this, [this](int characters) {
        m_revealed = characters;
        emit revealedChanged();
    });
    connect(&m_voice, &Voice::speakingFinished, this, [this] { m_rest.start(); });
    connect(&m_voice, &Voice::transcribed, this, &Backend::say);
    connect(&m_voice, &Voice::listenFailed, this, [this](const QString &message) {
        show({{"mood", "confused"}, {"line", message}});
    });

    // A reply's mood lingers a moment, then the dolphin goes back to idling,
    // and dozes off when left alone for ten minutes.
    m_rest.setSingleShot(true);
    m_rest.setInterval(5000);
    connect(&m_rest, &QTimer::timeout, this, [this] {
        if (!busy() && mic() == "idle")
            setMood("idle");
    });
    m_doze.setSingleShot(true);
    m_doze.setInterval(10 * 60 * 1000);
    connect(&m_doze, &QTimer::timeout, this, [this] {
        if (m_mood == "idle")
            setMood("sleepy");
    });
    m_doze.start();

    // The wake word hands over to a normal hands-free recording, but only
    // when the dolphin isn't already listening, thinking, or talking.
    connect(&m_wake, &Wake::changed, this, &Backend::wakeChanged);
    connect(&m_wake, &Wake::detected, this, [this] {
        if (mic() == "idle" && !busy() && !m_voice.speaking())
            listen();
    });
    connect(&m_voice, &Voice::handsFreeEnded, this, [this](bool heardSpeech) {
        if (heardSpeech) {
            pttStop();
        } else {
            m_voice.cancelListening();
            setMood("idle");
        }
    });
    m_wakePhrases = settings.value("wake/phrases", QStringList{"hey wexbide", "hey dolphin"}).toStringList();
    m_wakeEnabled = hardware && settings.value("wake/enabled", false).toBool();
    if (m_wakeEnabled)
        m_wake.start(m_wakePhrases);

    // The bar plugin draws the same dolphin, from frames written out once.
    if (hardware) {
        m_framesDirectory = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/wexxy/dolphin";
        m_animations = Lcd::exportAnimations(m_framesDirectory);
    }
    for (const auto signal : {&Backend::moodChanged, &Backend::lineChanged, &Backend::revealedChanged,
                              &Backend::heardChanged, &Backend::noticeChanged, &Backend::statusChanged,
                              &Backend::mutedChanged, &Backend::wakeChanged, &Backend::desktopChanged, &Backend::localChanged,
                              &Backend::confirmChanged})
        connect(this, signal, this, &Backend::stateChanged);

    if (!m_captures.isOpen())
        setNotice(tr("Can't open the capture library: %1").arg(m_captures.error()));
    else if (!m_brain.problem().isEmpty())
        setNotice(m_brain.problem());
}

QString Backend::mic() const {
    return m_voice.recording() ? "recording" : m_voice.transcribing() ? "transcribing" : "idle";
}

void Backend::setNotice(const QString &notice) {
    if (notice == m_notice)
        return;
    m_notice = notice;
    emit noticeChanged();
}

void Backend::setMood(const QString &mood, const QString &label) {
    if (!Chirp::moods().contains(mood))
        return;
    m_doze.start();
    if (mood == m_mood && label == m_label)
        return;
    m_mood = mood;
    m_label = label;
    emit moodChanged();
}

QString Backend::statusLine() const {
    if (!m_flipper.connected())
        return "Flipper: not connected. You have no Flipper tools right now.";
    QString line = "Flipper: connected";
    if (!m_flipper.firmware().isEmpty())
        line += ", firmware " + m_flipper.firmware();
    if (m_flipper.battery() >= 0)
        line += QString(", battery %1%").arg(m_flipper.battery());
    return line + ". Your tools this turn are everything you can do with it.";
}

QString Backend::desktopLine() const {
    if (!m_desktopEnabled)
        return "Desktop: the user has switched off your view of their screen, windows and selection. If they ask "
               "about those, say it is switched off and that the Desktop switch in the bar panel, or the D key in "
               "the Wexxy window, turns it back on.";
    QStringList can;
    for (const auto &tool : m_desktop.tools())
        can << tool.toObject().value("name").toString();
    return can.isEmpty() ? "Desktop: you can't see the user's screen or windows right now."
                         : "Desktop: when asked, you can use " + can.join(", ") + ".";
}

QJsonArray Backend::tools() const {
    QJsonArray list = m_flipper.tools();
    for (const auto &value : m_desktop.tools()) {
        // Reminders aren't a view of the desktop; the switch leaves them be.
        const QString name = value.toObject().value("name").toString();
        if (m_desktopEnabled || name == "set_reminder" || name == "list_reminders")
            list << value;
    }
    if (m_captures.isOpen()) {
        list << localTool("capture_search",
                          "Search earlier reads in the capture library, newest first. An empty query lists the latest.",
                          {{"query", QJsonObject{{"type", "string"}}}}, {"query"});
        list << localTool("capture_get", "The full decoded facts of one capture.",
                          {{"capture_id", QJsonObject{{"type", "integer"}}}}, {"capture_id"});
        list << localTool("capture_label",
                          "Give a capture a name the user can ask for it by, such as \"gym fob\" or \"TV remote\". "
                          "An empty label takes the name away. Searches match labels.",
                          {{"capture_id", QJsonObject{{"type", "integer"}}}, {"label", QJsonObject{{"type", "string"}}}},
                          {"capture_id", "label"});
    }
    list << localTool("remember",
                      "Keep a short note for future conversations: something the user asked you to remember, a "
                      "lasting preference, or a fact about their things. One fact per note, at most 300 characters. "
                      "Your notes are shown to you at the start of every turn.",
                      {{"note", QJsonObject{{"type", "string"}}}}, {"note"});
    list << localTool("forget", "Delete one of your notes by its id.",
                      {{"note_id", QJsonObject{{"type", "integer"}}}}, {"note_id"});
    // Run on Claude's servers, not here: nothing about this machine goes
    // with a search beyond the words he searches for.
    if (m_webEnabled && !m_brain.local())
        list << QJsonObject{{"type", "web_search_20260209"}, {"name", "web_search"}, {"max_uses", 3}};
    if (m_sandbox.problem().isEmpty())
        list << localTool("run_command",
                          "Run a shell command in your sandbox: a scratch folder at /work with bash, Python and the "
                          "usual command-line tools, and nothing else. No network, no access to the user's files, "
                          "and files you make stay only until Wexxy restarts. Pulled files and captures appear in "
                          "/work. Output is cut off after 16 KB.",
                          {{"command", QJsonObject{{"type", "string"}}},
                           {"timeout_s", QJsonObject{{"type", "integer"}, {"description", "Default 20, at most 120"}}}},
                          {"command"});
    return list;
}

void Backend::say(const QString &text) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return;
    if (!m_confirmText.isEmpty()) {
        // A plain yes or no answers the question that is waiting; anything
        // else is a new request, and the waiting action is dropped.
        static const QStringList yes{"yes", "yeah", "yep", "yup", "sure", "ok", "okay", "do it", "go ahead", "allow", "ja"};
        static const QStringList no{"no", "nope", "nah", "don't", "dont", "stop", "cancel", "deny", "nej"};
        QString word = trimmed.toLower();
        while (!word.isEmpty() && !word.back().isLetterOrNumber())
            word.chop(1);
        if (yes.contains(word) || no.contains(word))
            return answerConfirm(yes.contains(word) ? "yes" : "no");
    }
    // Speaking over the dolphin interrupts it.
    cancel();
    m_commandLog.clear();
    m_spokenEarly.clear();
    m_heard = trimmed;
    emit heardChanged();
    m_line.clear();
    m_revealed = 0;
    emit lineChanged();
    emit revealedChanged();
    setNotice(m_brain.problem());
    setMood("thinking");
    if (m_brain.problem().isEmpty())
        m_voice.speak("hm", "thinking", m_volume, m_muted || flipperSpeaker());
    const QString notes = m_notes.asPrompt();
    m_brain.ask(trimmed, tools(),
                statusLine() + "\n" + desktopLine()
                    + "\n\nYour notes from earlier conversations:\n"
                    + (notes.isEmpty() ? QString("(none yet)") : notes),
                QLocale().nativeLanguageName());
}

void Backend::pttStart() {
    if (m_voice.recording())
        return;
    cancel();
    QString error;
    if (!m_voice.startRecording(&error)) {
        show({{"mood", "worried"}, {"line", error}});
        return;
    }
    setMood("listening");
}

void Backend::pttStop() {
    if (!m_voice.recording())
        return;
    m_voice.stopRecording();
    setMood(m_voice.transcribing() ? "thinking" : "idle");
}

void Backend::answerConfirm(const QString &answer) {
    if (!m_confirmed)
        return;
    const bool allowed = answer == "yes" || answer == "always";
    if (answer == "always" && !m_trusted.contains(m_confirmKind)) {
        m_trusted << m_confirmKind;
        if (m_persist)
            QSettings("wexxy", "wexxy").setValue("confirm/always", m_trusted);
    }
    const auto confirmed = m_confirmed;
    m_confirmed = nullptr;
    m_confirmTimeout.stop();
    m_confirmText.clear();
    m_confirmDetail.clear();
    emit confirmChanged();
    confirmed(allowed);
}

void Backend::forgetTrust() {
    m_trusted.clear();
    if (m_persist)
        QSettings("wexxy", "wexxy").remove("confirm/always");
}

void Backend::setWeb(bool enabled) {
    if (enabled == m_webEnabled)
        return;
    m_webEnabled = enabled;
    if (m_persist)
        QSettings("wexxy", "wexxy").setValue("web/enabled", enabled);
    emit desktopChanged();
}

void Backend::configureLocal(bool enabled, const QString &url, const QString &model) {
    const bool was = m_brain.local();
    const QString before = m_brain.model() + m_brain.localUrl();
    if (enabled != was || (enabled && (url != m_brain.localUrl() || model != m_localModel)))
        cancel(); // the conversation starts over on the other model
    m_brain.setLocal(enabled, url, model);
    m_localModel = model.trimmed().isEmpty() ? QString(Brain::DefaultLocalModel) : model.trimmed();
    if (m_persist) {
        QSettings settings("wexxy", "wexxy");
        settings.setValue("local/enabled", enabled);
        settings.setValue("local/url", m_brain.localUrl());
        settings.setValue("local/model", m_localModel);
    }
    if (enabled == was && before == m_brain.model() + m_brain.localUrl())
        return;
    // "No API key" comes and goes with the switch.
    setNotice(m_brain.problem());
    emit localChanged();
}

void Backend::cancel() {
    m_rest.stop();
    if (m_confirmed) {
        // The turn is being dropped, and what it was about to do with it.
        m_confirmed = nullptr;
        m_confirmTimeout.stop();
        m_confirmText.clear();
        m_confirmDetail.clear();
        emit confirmChanged();
    }
    m_voice.stopSpeaking();
    m_brain.cancel();
    if (m_revealed != m_line.size()) {
        m_revealed = m_line.size();
        emit revealedChanged();
    }
}

void Backend::toggleMute() {
    m_muted = !m_muted;
    QSettings("wexxy", "wexxy").setValue("chirp/muted", m_muted);
    if (m_muted)
        m_voice.stopSpeaking();
    emit mutedChanged();
}

void Backend::toggleFlipperSpeaker() {
    m_flipperSpeaker = !m_flipperSpeaker;
    QSettings("wexxy", "wexxy").setValue("chirp/flipper", m_flipperSpeaker);
    emit mutedChanged();
    emit statusChanged();
}

void Backend::pttToggle() {
    if (m_voice.recording())
        pttStop();
    else
        pttStart();
}

void Backend::listen() {
    if (m_voice.recording())
        return;
    cancel();
    QString error;
    if (!m_voice.startRecording(&error, true)) {
        show({{"mood", "worried"}, {"line", error}});
        return;
    }
    setMood("listening");
    // With the main window out of sight, the little bar panel is where the
    // dolphin shows up.
    if (!m_windowVisible)
        QProcess::startDetached("omarchy-shell", {"-q", "snappy.wexbide", "open"});
}

void Backend::setWake(bool enabled) {
    m_wakeEnabled = enabled;
    QSettings("wexxy", "wexxy").setValue("wake/enabled", enabled);
    if (enabled)
        m_wake.start(m_wakePhrases);
    else
        m_wake.stop();
    emit wakeChanged();
}

void Backend::setDesktop(bool enabled) {
    if (enabled == m_desktopEnabled)
        return;
    m_desktopEnabled = enabled;
    if (m_persist)
        QSettings("wexxy", "wexxy").setValue("desktop/enabled", enabled);
    emit desktopChanged();
}

void Backend::toggleWake() {
    setWake(!m_wakeEnabled);
}

QJsonObject Backend::state() const {
    const QString animation = Lcd::animationFor(m_mood);
    return {{"mood", m_mood},
            {"label", m_label},
            {"heard", m_heard},
            {"line", m_line},
            {"revealed", m_revealed},
            {"mic", mic()},
            {"mic_problem", micProblem()},
            {"busy", busy()},
            {"model", model()},
            {"muted", m_muted},
            {"speaker", flipperSpeaker() ? "flipper" : "laptop"},
            {"notice", m_notice},
            {"animation", QJsonObject{{"name", animation},
                                      {"directory", m_framesDirectory},
                                      {"frames", m_animations.value(animation).toObject().value("frames").toInt()},
                                      {"rate", m_animations.value(animation).toObject().value("rate").toInt(2)}}},
            {"wake", QJsonObject{{"enabled", m_wakeEnabled},
                                 {"listening", wakeListening()},
                                 {"phrase", wakePhrase()},
                                 {"problem", wakeProblem()}}},
            {"desktop", QJsonObject{{"enabled", m_desktopEnabled}, {"available", !m_desktop.tools().isEmpty()}}},
            {"web", m_webEnabled},
            {"local", QJsonObject{{"enabled", m_brain.local()}, {"url", m_brain.localUrl()}, {"model", m_localModel}}},
            {"confirm", QJsonObject{{"text", m_confirmText}, {"detail", m_confirmDetail}}},
            {"flipper", QJsonObject{{"connected", flipperConnected()},
                                    {"firmware", firmware()},
                                    {"battery", battery()},
                                    {"mirroring", !m_screen.isEmpty()},
                                    {"problem", flipperProblem()}}}};
}

void Backend::speak(const QString &line, const QString &mood) {
    show({{"mood", Chirp::moods().contains(mood) ? mood : "happy"}, {"line", line}});
}

// Every successful read lands in the library; cards refer to it by id so
// the bytes on screen are the bytes that were read. A copy also goes into
// the sandbox, where the dolphin can work on it.
QJsonObject Backend::keepCapture(QJsonObject result) {
    QJsonObject data = result.value("data").toObject();
    if (!result.value("ok").toBool() || !data.contains("kind"))
        return result;

    QString sandboxPath;
    if (data.contains("content_base64")) {
        // A file pulled off the SD card: keep the bytes on disk, and give
        // the model a preview instead of the whole thing.
        const QByteArray content = QByteArray::fromBase64(data.take("content_base64").toString().toLatin1());
        const QString name = data.value("name").toString();
        QDir().mkpath(m_captures.directory() + "/files");
        sandboxPath = m_sandbox.place(name, content);
        data["raw_hex"] = QString::fromLatin1(content.left(512).toHex().toUpper());
        data["preview"] = QString::fromUtf8(content.left(1500));
        const int id = m_captures.add(data);
        if (id > 0) {
            QFile file(QString("%1/files/%2-%3").arg(m_captures.directory()).arg(id).arg(QFileInfo(name).fileName()));
            if (file.open(QIODevice::WriteOnly))
                file.write(content);
            result["capture_id"] = id;
        }
    } else {
        const int id = m_captures.add(data);
        if (id > 0) {
            result["capture_id"] = id;
            // The same bytes read before: the same tag, card or button.
            const QJsonArray before = m_captures.sameAs(data.value("kind").toString(), data.value("raw_hex").toString(), id);
            if (!before.isEmpty())
                data["seen_before"] = before;
            sandboxPath = m_sandbox.place(QString("capture-%1.json").arg(id),
                                          QJsonDocument(data).toJson(QJsonDocument::Indented));
        }
    }
    if (!sandboxPath.isEmpty())
        data["sandbox_path"] = sandboxPath;
    result["data"] = data;
    return result;
}

void Backend::runTool(const QString &name, const QJsonObject &input, std::function<void(const QJsonObject &)> done) {
    // Tools that act for the user, rather than read or listen, wait for a
    // yes: once per action, or once per kind of action if they say "always".
    const bool desktopTool = Desktop::handles(name);
    const QString kind = desktopTool ? Desktop::confirmKind(name) : name == "emulate_saved" ? QString("emulate") : QString();
    const bool offered = [this, name] {
        for (const auto &tool : tools())
            if (tool.toObject().value("name").toString() == name)
                return true;
        return false;
    }();
    if (kind.isEmpty() || m_trusted.contains(kind) || !offered)
        return perform(name, input, done);
    if (m_confirmed)
        return done(Flipper::failure("busy", "Another action is still waiting for the user's answer."));

    const QJsonObject asked = desktopTool ? Desktop::describe(name, input)
        : QJsonObject{{"summary", tr("Have the Flipper act as this saved tag?")}, {"detail", input.value("path").toString()}};
    m_confirmKind = kind;
    m_confirmText = asked.value("summary").toString();
    m_confirmDetail = asked.value("detail").toString();
    m_confirmed = [this, name, input, done](bool allowed) {
        if (allowed)
            return perform(name, input, done);
        m_commandLog << QVariant(QStringList{name, tr("you said no")});
        setMood("thinking");
        done(Flipper::failure("denied", "The user said no. Don't ask again this turn; tell them it wasn't done."));
    };
    m_confirmTimeout.start();
    setMood("working", tr("waiting for your OK"));
    emit confirmChanged();
    // With the main window out of sight, the bar panel asks.
    if (!m_windowVisible && !m_framesDirectory.isEmpty())
        QProcess::startDetached("omarchy-shell", {"-q", "snappy.wexbide", "open"});
}

bool Backend::runLocalTool(const QString &name, const QJsonObject &input, std::function<void(const QJsonObject &)> done) {
    if (name == "capture_label") {
        const int id = input.value("capture_id").toInt(-1);
        done(m_captures.setLabel(id, input.value("label").toString())
                 ? QJsonObject{{"ok", true}, {"data", m_captures.get(id)}}
                 : Flipper::failure("bad_args", "No capture has that id."));
        return true;
    }
    if (name == "remember") {
        QString error;
        const int id = m_notes.add(input.value("note").toString(), &error);
        if (id > 0)
            m_commandLog << QVariant(QStringList{"remember", input.value("note").toString().simplified().left(300)});
        done(id > 0 ? QJsonObject{{"ok", true}, {"data", QJsonObject{{"note_id", id}}}} : Flipper::failure("bad_args", error));
        return true;
    }
    if (name == "forget") {
        const int id = input.value("note_id").toInt(-1);
        const bool removed = m_notes.remove(id);
        if (removed)
            m_commandLog << QVariant(QStringList{"forget", tr("note %1").arg(id)});
        done(removed ? QJsonObject{{"ok", true}, {"data", QJsonObject{{"forgotten", id}}}}
                     : Flipper::failure("bad_args", "No note has that id."));
        return true;
    }
    return false;
}

void Backend::perform(const QString &name, const QJsonObject &input, std::function<void(const QJsonObject &)> done) {
    if (runLocalTool(name, input, done))
        return;
    if (name == "capture_search") {
        done({{"ok", true}, {"data", QJsonObject{{"captures", m_captures.search(input.value("query").toString())}}}});
        return;
    }
    if (name == "capture_get") {
        const QJsonObject capture = m_captures.get(input.value("capture_id").toInt(-1));
        done(capture.isEmpty() ? Flipper::failure("bad_args", "No capture has that id.")
                               : QJsonObject{{"ok", true}, {"data", capture}});
        return;
    }
    if (name == "run_command") {
        const QString command = input.value("command").toString();
        setMood("working", tr("running a command"));
        m_sandbox.run(command, input.value("timeout_s").toInt(20), [this, command, done](const QJsonObject &result) {
            // What he ran is always put in front of the user, whatever he
            // chooses to say about it.
            QString shown = result.value("ok").toBool()
                ? result.value("output").toString().trimmed()
                : result.value("error").toObject().value("message").toString();
            if (result.value("timed_out").toBool())
                shown += "\n" + tr("(stopped: took too long)");
            else if (result.value("ok").toBool() && result.value("exit_code").toInt() != 0)
                shown += "\n" + tr("(exit code %1)").arg(result.value("exit_code").toInt());
            m_commandLog << QVariant(QStringList{"$ " + command.left(400), shown.left(600)});
            setMood("thinking");
            done(result);
        });
        return;
    }

    if (Desktop::handles(name) && !m_desktopEnabled && name != "set_reminder" && name != "list_reminders") {
        done(Desktop::failure("not_supported", "The view of the desktop is switched off."));
        return;
    }
    if (Desktop::handles(name)) {
        setMood("working", name == "list_windows" ? tr("checking your windows")
                         : name == "look_at_desktop" ? tr("looking at your screen")
                         : name == "read_selection" ? tr("reading your selection")
                         : name == "set_reminder" || name == "list_reminders" ? tr("minding the clock")
                         : tr("working on your desktop"));
        m_desktop.call(name, input, [this, done, name, input](const QJsonObject &result) {
            // Every look at the desktop is put in front of the user, like
            // the commands he runs.
            const QJsonObject data = result.value("data").toObject();
            m_commandLog << QVariant(QStringList{
                name,
                !result.value("ok").toBool() ? result.value("error").toObject().value("message").toString().left(600)
                : name == "look_at_desktop" ? data.value("showing").toString().left(200)
                : name == "read_selection" ? data.value("source").toString()
                : name == "copy_text" || name == "type_text" ? input.value("text").toString().left(200)
                : name == "open_on_desktop" ? data.value("opened").toString().left(200)
                : name == "set_reminder" ? tr("in %1 minutes").arg(input.value("minutes").toInt())
                : tr("done")});
            setMood("thinking");
            done(result);
        });
        return;
    }

    static const QStringList control{"open_app", "close_app", "press_buttons", "ir_send", "ir_universal", "emulate_saved"};
    setMood("working", name == "rfid_read" ? tr("reading 125 kHz")
                     : name == "nfc_read" ? tr("reading NFC")
                     : name == "identify_card" ? tr("working out what this is")
                     : name == "subghz_listen" ? tr("listening on sub-GHz")
                     : name == "survey_files" ? tr("reading the SD card")
                     : name == "emulate_saved" ? tr("acting as your tag")
                     : name == "look_at_screen" ? tr("looking at the screen")
                     : name == "ir_send" || name == "ir_universal" ? tr("sending infrared")
                     : control.contains(name) || name == "list_apps" ? tr("driving the Flipper")
                     : name == "ir_receive" ? tr("waiting for a remote press")
                     : name == "wifi_scan" ? tr("listening for Wi-Fi networks")
                     : name == "wifi_deauth_watch" ? tr("watching for deauth frames")
                     : name == "list_files" || name == "pull_file" ? tr("reading the SD card")
                     : tr("asking the Flipper"));
    m_flipper.call(name, input, [this, done, name, input](QJsonObject result) {
        setMood("thinking");
        if (control.contains(name)) {
            // Whatever he did to the Flipper is put in front of the user,
            // like the commands he runs.
            const QString detail = QString::fromUtf8(QJsonDocument(input).toJson(QJsonDocument::Compact));
            m_commandLog << QVariant(QStringList{
                (name + " " + (detail == "{}" ? QString() : detail)).trimmed().left(400),
                result.value("ok").toBool() ? tr("done")
                                            : result.value("error").toObject().value("message").toString().left(600)});
        }
        if (name == "look_at_screen" && result.value("ok").toBool()) {
            // The model gets the screen as a picture, black on white and
            // four times the size so small text is legible.
            const QByteArray frame = QByteArray::fromBase64(
                result.value("data").toObject().value("frame_base64").toString().toLatin1());
            QImage picture(Lcd::Width, Lcd::Height, QImage::Format_RGB32);
            picture.fill(Qt::white);
            QPainter(&picture).drawImage(0, 0, Lcd::fromScreenFrame(frame));
            QByteArray png;
            QBuffer buffer(&png);
            buffer.open(QIODevice::WriteOnly);
            picture.scaled(Lcd::Width * 4, Lcd::Height * 4).save(&buffer, "PNG");
            result["data"] = QJsonObject{{"width", Lcd::Width}, {"height", Lcd::Height}};
            result["image_png_base64"] = QString::fromLatin1(png.toBase64());
        }
        done(keepCapture(result));
    });
}

QVariantList Backend::resolveCards(const QJsonArray &cards) const {
    QVariantList list;
    for (const auto &value : cards) {
        const QJsonObject card = value.toObject();
        const QString type = card.value("type").toString();
        QVariantMap map{{"type", type}, {"title", card.value("title").toString()}};

        if (type == "bits" || type == "hex") {
            const QJsonObject data = m_captures.get(card.value("capture_id").toInt(-1)).value("data").toObject();
            QVariantList rows;
            if (type == "bits") {
                rows = rowsOf(data.value("bit_groups").toArray());
            } else {
                const QByteArray raw = QByteArray::fromHex(data.value("raw_hex").toString().toLatin1());
                for (int offset = 0; offset < raw.size(); offset += 8) {
                    const QByteArray chunk = raw.mid(offset, 8);
                    QString ascii;
                    for (const char byte : chunk)
                        ascii += (byte >= 32 && byte < 127) ? QChar(byte) : QChar('.');
                    rows << QVariant(QStringList{QString("%1").arg(offset, 4, 16, QChar('0')),
                                                 QString::fromLatin1(chunk.toHex(' ').toUpper()), ascii});
                }
                for (const auto &field : data.value("fields").toArray()) {
                    const QJsonArray range = field.toObject().value("bytes").toArray();
                    rows << QVariant(QStringList{QString("%1-%2").arg(range.at(0).toInt()).arg(range.at(1).toInt()),
                                                 field.toObject().value("name").toString(), ""});
                }
            }
            if (rows.isEmpty()) {
                // Never fall back to text the model typed for byte cards.
                map["type"] = "alert";
                map["text"] = tr("Capture %1 has no data for this card.").arg(card.value("capture_id").toInt());
            }
            map["rows"] = rows;
        } else if (type == "explain") {
            const QJsonObject levels = card.value("levels").toObject();
            map["levels"] = QStringList{levels.value("basics").toString(), levels.value("bytes").toString(),
                                        levels.value("protocol").toString()};
        } else if (type == "alert" || type == "note") {
            map["text"] = card.value("text").toString();
        } else {
            map["rows"] = rowsOf(card.value("rows").toArray());
        }
        list << map;
    }
    return list;
}

void Backend::show(const QJsonObject &reply) {
    // A line that started early is left to finish; only what came after it
    // is filled in.
    const bool spoken = !m_spokenEarly.isEmpty() && m_spokenEarly == reply.value("line").toString().trimmed();
    m_spokenEarly.clear();
    if (!spoken)
        m_rest.stop();
    m_line = spoken ? m_line : reply.value("line").toString();
    if (!spoken)
        m_revealed = 0;
    m_cards = resolveCards(reply.value("cards").toArray());
    if (!m_commandLog.isEmpty()) {
        m_cards << QVariantMap{{"type", "kv"}, {"title", tr("Commands he ran")}, {"rows", m_commandLog}};
        m_commandLog.clear();
    }
    m_followUps.clear();
    for (const auto &followUp : reply.value("follow_ups").toArray())
        m_followUps << followUp.toString();
    emit cardsChanged();
    if (spoken)
        return;
    emit lineChanged();
    emit revealedChanged();
    setMood(reply.value("mood").toString("happy"));
    m_voice.speak(m_line, m_mood, m_volume, m_muted || flipperSpeaker());
}

QString Backend::cardMarkdown(const QVariantMap &card) {
    QString text = "### " + card.value("title").toString() + "\n\n";
    const QString type = card.value("type").toString();
    if (type == "explain") {
        const QStringList levels = card.value("levels").toStringList();
        const QStringList names{tr("Basics"), tr("Bytes"), tr("Protocol")};
        for (int i = 0; i < levels.size() && i < 3; ++i)
            text += "**" + names[i] + "**\n\n" + levels[i] + "\n\n";
    } else if (type == "alert" || type == "note") {
        text += card.value("text").toString() + "\n";
    } else {
        for (const auto &row : card.value("rows").toList()) {
            const QStringList cells = row.toStringList();
            text += type == "kv" && cells.size() >= 2 ? "- **" + cells[0] + "**: " + cells.mid(1).join(" ") + "\n"
                                                     : "- `" + cells.join("  ") + "`\n";
        }
    }
    return text.trimmed() + "\n";
}

void Backend::copyCard(int index) {
    if (index < 0 || index >= m_cards.size())
        return;
    QGuiApplication::clipboard()->setText(cardMarkdown(m_cards[index].toMap()));
}

QJsonObject Backend::command(const QJsonObject &request) {
    const QString name = request.value("cmd").toString();
    const QString text = request.value("text").toString();
    if (name == "say") {
        say(text);
    } else if (name == "ptt") {
        if (text == "start") pttStart();
        else if (text == "stop") pttStop();
        else if (text == "toggle") pttToggle();
        else return Flipper::failure("bad_args", "ptt takes start, stop, or toggle");
    } else if (name == "mood") {
        if (!Chirp::moods().contains(text))
            return Flipper::failure("bad_args", "moods: " + Chirp::moods().join(", "));
        setMood(text);
    } else if (name == "speak") {
        speak(text, request.value("mood").toString("happy"));
    } else if (name == "status") {
        QStringList names;
        for (const auto &tool : tools())
            names << tool.toObject().value("name").toString();
        QJsonObject status = state();
        status["ok"] = true;
        status["tools"] = QJsonArray::fromStringList(names);
        return status;
    } else if (name == "listen") {
        listen();
    } else if (name == "cancel") {
        m_voice.cancelListening();
        cancel();
        setMood("idle");
    } else if (name == "wake") {
        if (text == "on") setWake(true);
        else if (text == "off") setWake(false);
        else if (text == "toggle") toggleWake();
        else return Flipper::failure("bad_args", "wake takes on, off, toggle, or setup");
        if (m_wakeEnabled && !m_wake.problem().isEmpty())
            return Flipper::failure("internal", m_wake.problem());
    } else if (name == "confirm") {
        if (text == "reset") {
            forgetTrust();
        } else if (text != "yes" && text != "no" && text != "always") {
            return Flipper::failure("bad_args", "confirm takes yes, no, always, or reset");
        } else if (m_confirmText.isEmpty()) {
            return Flipper::failure("bad_args", "Nothing is waiting for an answer.");
        } else {
            answerConfirm(text);
        }
    } else if (name == "web") {
        if (text == "on") setWeb(true);
        else if (text == "off") setWeb(false);
        else if (text == "toggle") setWeb(!m_webEnabled);
        else return Flipper::failure("bad_args", "web takes on, off, or toggle");
    } else if (name == "local") {
        const QString argument = text.section(' ', 1).trimmed();
        if (text == "on") setLocal(true);
        else if (text == "off") setLocal(false);
        else if (text == "toggle") toggleLocal();
        else if (text.startsWith("model ") && !argument.isEmpty()) configureLocal(m_brain.local(), m_brain.localUrl(), argument);
        else if (text.startsWith("url ") && !argument.isEmpty()) configureLocal(m_brain.local(), argument, m_localModel);
        else return Flipper::failure("bad_args", "local takes on, off, toggle, model NAME, or url URL");
        return {{"ok", true}, {"local", m_brain.local()}, {"url", m_brain.localUrl()}, {"model", m_localModel}};
    } else if (name == "desktop") {
        if (text == "on") setDesktop(true);
        else if (text == "off") setDesktop(false);
        else if (text == "toggle") toggleDesktop();
        else return Flipper::failure("bad_args", "desktop takes on, off, or toggle");
    } else if (name == "open") {
        emit windowRequested(true);
    } else if (name == "hide") {
        emit windowRequested(false);
    } else {
        return Flipper::failure("bad_args", "unknown command " + name);
    }
    return {{"ok", true}};
}
