// wexxy — a voice AI dolphin that reads and explains what your Flipper Zero finds.

#include <unistd.h>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QProcess>
#include <QSaveFile>
#include <QFile>
#include <QGuiApplication>
#include <QIcon>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTextStream>
#include <QUrl>

#include "backend.h"
#include "lcd.h"
#include "theme.h"
#include "translator.h"

namespace {

QString socketPath() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)).filePath("wexxy.sock");
}

const char *Usage =
    "Usage: wexxy [COMMAND]\n\n"
    "With no command, wexxy opens its window. The commands below talk to the\n"
    "window that is already open, so they work from a Hyprland bind or a script.\n\n"
    "  say TEXT                 ask the dolphin something, as if typed\n"
    "  ask TEXT                 the same, with whatever is piped in sent along: make 2>&1 | wexxy ask why\n"
    "  ptt start|stop|toggle    begin or end a push-to-talk recording\n"
    "  speak TEXT [--mood M]    make the dolphin chirp a line\n"
    "  mood M                   set the dolphin's mood\n"
    "  listen                   listen hands-free and send when you stop talking\n"
    "  status [--json]          Flipper, microphone, and model state\n"
    "  tool NAME [JSON]         run one of the dolphin's tools and print its result\n"
    "  open | hide | quit       show or hide the main window, or stop Wexxy\n"
    "  wake on|off|toggle       turn the wake word on or off\n"
    "  conversation on|off|toggle  keep listening while and after he answers a spoken question, or not\n"
    "  desktop on|off|toggle    let the dolphin see your windows, screen and selection, or not\n"
    "  confirm yes|no|always    answer an action he is waiting to do; `confirm reset` makes him ask again\n"
    "  web on|off|toggle        let him look things up on the web, or not\n"
    "  events [on|off|toggle]   follow the shared event bus (snappy-event), or not; alone, shows it\n"
    "  local on|off|toggle      think with your own Ollama server instead of Claude\n"
    "  local model NAME         which model on that server (e.g. gemma4:26b)\n"
    "  local url URL            where that server is (e.g. http://host:11434)\n"
    "  watch on|off|toggle      have the Flipper keep reading, and him say what each tag is\n"
    "  project [PATH|off]       give him one folder to read, search and (after asking) change; alone, shows it\n"
    "  project allow COMMAND    let him run that exact command in the project, such as bin/test\n"
    "  project forget COMMAND   take a command off the project's list\n"
    "  wake setup               install the wake word's speech recognizer\n"
    "  plugin install           install the Omarchy bar plugin (snappy.wexbide)\n"
    "  wifi list                this machine's own Wi-Fi radio: networks in range\n"
    "  wifi status              which network this machine is joined to\n"
    "  wifi connect SSID [PW]   join a network with this machine's radio (nmcli)\n\n"
    "  --background             start without a window, for the bar plugin\n";

// `wexxy wifi ...` drives this machine's own Wi-Fi through NetworkManager's
// nmcli. It joins and lists with the host's radio, nothing to do with the
// Flipper or the Mayhem board, and never transmits anything but an ordinary
// association. Human-run only: there is deliberately no wifi_connect tool, so
// the dolphin can't put the machine on a network by itself.
int wifiControl(const QStringList &arguments) {
    QTextStream out(stdout), err(stderr);
    const QString sub = arguments.value(1);
    if (sub == "list") {
        return QProcess::execute("nmcli", {"-f", "IN-USE,SSID,SIGNAL,SECURITY,CHAN", "device", "wifi", "list"});
    }
    if (sub == "status") {
        return QProcess::execute("nmcli", {"-f", "DEVICE,TYPE,STATE,CONNECTION", "device", "status"});
    }
    if (sub == "connect") {
        const QString ssid = arguments.value(2);
        if (ssid.isEmpty()) {
            err << "Usage: wexxy wifi connect SSID [PASSWORD]\n"
                   "With no PASSWORD, the saved key is used, or type one when nmcli asks.\n";
            return 1;
        }
        QStringList nm{"device", "wifi", "connect", ssid};
        // A password on the command line shows up in `ps`; prefer stdin.
        QString password = arguments.value(3);
        if (password.isEmpty()) {
            out << "Password for \"" << ssid << "\" (blank to use a saved key): ";
            out.flush();
            // EOF on a non-interactive stdin reads back empty, which falls
            // through to any key NetworkManager already has for the network.
            password = QTextStream(stdin).readLine();
        }
        if (!password.isEmpty())
            nm << "password" << password;
        const int code = QProcess::execute("nmcli", nm);
        if (code != 0)
            err << "Couldn't join \"" << ssid << "\". Check the name and password.\n";
        return code;
    }
    err << "Usage: wexxy wifi list | status | connect SSID [PASSWORD]\n";
    return 1;
}

// Runs a script that travels inside the binary.
int wakeSetup() {
    QFile script(":/wake/setup.sh");
    if (!script.open(QIODevice::ReadOnly))
        return 1;
    QProcess shell;
    shell.setProcessChannelMode(QProcess::ForwardedChannels);
    shell.start("sh", {"-s"});
    shell.write(script.readAll());
    shell.closeWriteChannel();
    shell.waitForFinished(-1);
    return shell.exitStatus() == QProcess::NormalExit ? shell.exitCode() : 1;
}

// Copies the bar plugin out of the binary into the user's plugin folder,
// where the Omarchy shell picks it up, then puts it on the bar.
int pluginInstall() {
    QTextStream out(stdout), err(stderr);
    const QString target = QDir::homePath() + "/.config/omarchy/plugins/snappy.wexbide";
    // The shell keeps a plugin's QML in memory once loaded, so an update to
    // a plugin that is already on the bar only shows after a shell restart.
    bool updated = false;
    QDirIterator files(":/plugin", QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const QString source = files.next();
        if (QFileInfo(source).isDir())
            continue;
        const QString path = target + source.mid(QString(":/plugin").size());
        QDir().mkpath(QFileInfo(path).absolutePath());
        // Written beside the target and renamed, so the shell never loads
        // half a file.
        QFile in(source), old(path);
        QSaveFile file(path);
        const QByteArray content = in.open(QIODevice::ReadOnly) ? in.readAll() : QByteArray();
        if (old.open(QIODevice::ReadOnly) && old.readAll() != content)
            updated = true;
        if (!in.isOpen() || !file.open(QIODevice::WriteOnly) || file.write(content) < 0
            || !file.commit()) {
            err << "Can't write " << path << "\n";
            return 1;
        }
    }
    out << "Installed the plugin in " << target << "\n";
    out.flush();
    // The shell has to notice the new folder before it can enable it.
    QProcess::execute("omarchy-shell", {"-q", "shell", "rescanPlugins"});
    if (QProcess::execute("omarchy", {"plugin", "enable", "snappy.wexbide"}) != 0) {
        err << "Couldn't put it on the bar. Run: omarchy plugin enable snappy.wexbide\n";
        return 1;
    }
    if (updated) {
        out << "The plugin changed, so the Omarchy shell is restarting to load it.\n";
        out.flush();
        if (QProcess::execute("omarchy-restart-shell", {}) != 0) {
            err << "Couldn't restart the shell. Run: omarchy restart shell\n";
            return 1;
        }
    }
    return 0;
}

// Sends one command to the running window and prints its answer. Exits 0 on
// success and 1 with the reason on stderr otherwise.
int control(const QStringList &arguments) {
    QTextStream out(stdout), err(stderr);
    const QString name = arguments.value(0);
    if (name == "help" || name == "--help" || name == "-h") {
        out << Usage;
        return 0;
    }
    if (name == "wake" && arguments.value(1) == "setup")
        return wakeSetup();
    if (name == "plugin" && arguments.value(1) == "install")
        return pluginInstall();
    if (name == "wifi")
        return wifiControl(arguments);
    const bool json = arguments.contains("--json");
    QJsonObject request{{"cmd", name}};
    const int mood = arguments.indexOf("--mood");
    if (mood >= 0)
        request["mood"] = arguments.value(mood + 1);
    QStringList words;
    for (int i = 1; i < arguments.size(); ++i) {
        if (arguments[i] == "--json") continue;
        if (arguments[i] == "--mood") { ++i; continue; }
        words << arguments[i];
    }
    request["text"] = words.join(' ');
    if (name == "project" && !words.isEmpty() && !QStringList{"off", "allow", "forget"}.contains(words.first())) {
        // A folder is named from where the command was typed.
        request["text"] = QDir::current().absoluteFilePath(words.join(' '));
    }
    if (name == "ask") {
        // Output piped in goes along with the question; the end of it is
        // what matters when something failed.
        QString piped;
        if (!isatty(STDIN_FILENO)) {
            QFile input;
            if (input.open(stdin, QIODevice::ReadOnly))
                piped = QString::fromUtf8(input.readAll()).trimmed();
        }
        const int limit = 12000;
        if (piped.size() > limit)
            piped = "[... the start is left out ...]\n" + piped.right(limit);
        request["cmd"] = "say";
        if (words.isEmpty() && piped.isEmpty()) {
            err << "ask needs a question, something piped in, or both.\n";
            return 1;
        }
        request["text"] = (words.isEmpty() ? QString("What does this output from my terminal say?") : words.join(' '))
                          + (piped.isEmpty() ? QString() : "\n\nOutput from my terminal:\n" + piped);
    }
    if (name == "tool") {
        // wexxy tool NAME ['{"json": "input"}']
        request["text"] = words.value(0);
        request["input"] = words.mid(1).join(' ');
    }

    QLocalSocket socket;
    socket.connectToServer(socketPath());
    if (!socket.waitForConnected(1000)) {
        err << "wexxy isn't running. Start it from the app launcher or run `wexxy`.\n";
        return 1;
    }
    socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + "\n");
    if (!socket.waitForReadyRead(name == "tool" ? 150000 : 5000)) {
        err << "wexxy didn't answer.\n";
        return 1;
    }
    const QByteArray line = socket.readLine();
    const QJsonObject reply = QJsonDocument::fromJson(line).object();
    if (!reply.value("ok").toBool()) {
        err << reply.value("error").toObject().value("message").toString("failed") << "\n";
        return 1;
    }
    if (json || name == "tool") {
        out << line;
    } else if (name == "watch") {
        out << (reply.value("watching").toBool() ? "Watching for tags: on\n" : "Watching for tags: off\n");
    } else if (name == "project") {
        if (reply.value("root").toString().isEmpty()) {
            out << "Project: none. He can't see any of your files.\n";
        } else {
            out << "Project: " << reply.value("root").toString() << "\n";
            QStringList commands;
            for (const auto &command : reply.value("commands").toArray())
                commands << command.toString();
            out << "Commands he may run: " << (commands.isEmpty() ? QString("none") : commands.join(" | ")) << "\n";
        }
    } else if (name == "events") {
        out << (reply.value("events").toBool() ? "Event bus: on" : "Event bus: off") << " ("
            << reply.value("path").toString() << ")\n";
    } else if (name == "local") {
        out << (reply.value("local").toBool() ? "Local: on" : "Local: off") << " ("
            << reply.value("model").toString() << " at " << reply.value("url").toString() << ")\n";
    } else if (name == "status") {
        const QJsonObject flipper = reply.value("flipper").toObject();
        out << "Flipper: " << (flipper.value("connected").toBool()
                                   ? QString("connected, firmware %1, battery %2%")
                                         .arg(flipper.value("firmware").toString("?"))
                                         .arg(flipper.value("battery").toInt())
                                   : QString("not connected")) << "\n"
            << "Mood: " << reply.value("mood").toString() << "\n"
            << "Microphone: " << reply.value("mic").toString() << "\n"
            << "Model: " << reply.value("model").toString() << "\n";
        if (!reply.value("notice").toString().isEmpty())
            out << "Notice: " << reply.value("notice").toString() << "\n";
    }
    return 0;
}

}

int main(int argc, char *argv[]) {
    // Control commands need no display.
    const bool background = argc == 2 && QByteArray(argv[1]) == "--background";
    if (argc > 1 && !background) {
        QCoreApplication core(argc, argv);
        return control(core.arguments().mid(1));
    }

    QGuiApplication app(argc, argv);
    app.setApplicationName("wexxy");
    app.setApplicationVersion("0.1.0");

    // Matches the window to wexxy.desktop, so the compositor (Wayland app_id)
    // and the launcher pick up the installed icon.
    app.setDesktopFileName("wexxy");
    app.setWindowIcon(QIcon::fromTheme("wexxy"));

    // One dolphin at a time: a second launch brings up nothing new.
    {
        QLocalSocket probe;
        probe.connectToServer(socketPath());
        if (probe.waitForConnected(300)) {
            // Already running, perhaps in the background: show that window.
            if (!background) {
                probe.write("{\"cmd\":\"open\"}\n");
                probe.waitForBytesWritten(1000);
                probe.waitForReadyRead(1000);
            }
            return 0;
        }
    }

    QQuickStyle::setStyle("Material");

    // Installed before anything is translated, and every qsTr() binding is
    // re-evaluated when the Omarchy language changes.
    Translator translator;
    app.installTranslator(&translator);

    Theme theme;
    Backend backend;
    backend.setBackground(background);
    app.setQuitOnLastWindowClosed(!background);

    QLocalServer server;
    QLocalServer::removeServer(socketPath());
    server.listen(socketPath());
    // Clients that sent `subscribe` (the bar plugin) get the state again
    // every time it changes.
    QList<QLocalSocket *> subscribers;
    const auto stateLine = [&backend] {
        return QJsonDocument(QJsonObject{{"state", backend.state()}}).toJson(QJsonDocument::Compact) + "\n";
    };
    QObject::connect(&backend, &Backend::stateChanged, &server, [&subscribers, stateLine] {
        const QByteArray line = stateLine();
        for (QLocalSocket *subscriber : subscribers)
            subscriber->write(line);
    });
    QObject::connect(&server, &QLocalServer::newConnection, &backend, [&] {
        while (QLocalSocket *client = server.nextPendingConnection()) {
            QObject::connect(client, &QLocalSocket::disconnected, &server, [client, &subscribers] {
                subscribers.removeAll(client);
                client->deleteLater();
            });
            QObject::connect(client, &QLocalSocket::readyRead, &backend, [client, &backend, &subscribers, stateLine] {
                while (client->canReadLine()) {
                    const QJsonObject request = QJsonDocument::fromJson(client->readLine()).object();
                    const QString name = request.value("cmd").toString();
                    if (name == "subscribe") {
                        if (!subscribers.contains(client))
                            subscribers << client;
                        client->write(stateLine());
                    } else if (name == "tool") {
                        // Runs one of the dolphin's own tools, with the same
                        // limits he has. The answer comes when it is done.
                        const QJsonObject input = QJsonDocument::fromJson(request.value("input").toString().toUtf8()).object();
                        backend.runTool(request.value("text").toString(), input,
                                        [&backend, socket = QPointer<QLocalSocket>(client)](const QJsonObject &result) {
                            backend.setMood("idle");
                            if (socket)
                                socket->write(QJsonDocument(result).toJson(QJsonDocument::Compact) + "\n");
                        });
                    } else if (name == "quit") {
                        client->write("{\"ok\":true}\n");
                        client->flush();
                        // exit() rather than quit(): in the background the
                        // window refuses to close, and quit() gives up then.
                        QCoreApplication::exit(0);
                    } else {
                        client->write(QJsonDocument(backend.command(request)).toJson(QJsonDocument::Compact) + "\n");
                    }
                }
            });
        }
    });

    qmlRegisterType<Lcd>("Wexxy", 1, 0, "Lcd");

    QQmlApplicationEngine engine;
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;

    return app.exec();
}
