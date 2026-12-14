#include "desktop.h"
#include "terminal.h"

#include <QBuffer>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QUrl>
#include <QImage>
#include <QJsonDocument>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>
#include <QTimer>

namespace {

const QStringList Names{"list_windows", "look_at_desktop", "read_selection", "copy_text", "type_text",
                        "manage_window", "switch_workspace", "open_on_desktop", "find_apps", "set_reminder",
                        "list_reminders", "read_terminal", "open_terminal", "wait"};

QJsonObject tool(const QString &name, const QString &description, const QJsonObject &properties) {
    return {{"name", name},
            {"description", description},
            {"tier", Desktop::confirmKind(name).isEmpty() ? "read" : "control"},
            {"input_schema", QJsonObject{{"type", "object"}, {"properties", properties}, {"required", QJsonArray()}}}};
}

bool installed(const QString &program) { return !QStandardPaths::findExecutable(program).isEmpty(); }

// The workspaces that are on a screen right now, special ones included.
QSet<int> showing(const QJsonArray &monitors) {
    QSet<int> ids;
    for (const auto &value : monitors) {
        const QJsonObject monitor = value.toObject();
        ids << monitor.value("activeWorkspace").toObject().value("id").toInt();
        const int special = monitor.value("specialWorkspace").toObject().value("id").toInt();
        if (special != 0)
            ids << special;
    }
    return ids;
}

bool onScreen(const QJsonObject &client, const QSet<int> &visible) {
    return !client.value("hidden").toBool() && visible.contains(client.value("workspace").toObject().value("id").toInt());
}

}

Desktop::Desktop(bool enabled, QObject *parent) : QObject(parent) {
    if (!enabled)
        return;
    m_windows = installed("hyprctl") && qEnvironmentVariableIsSet("HYPRLAND_INSTANCE_SIGNATURE");
    m_pictures = m_windows && installed("grim");
    const bool wayland = qEnvironmentVariableIsSet("WAYLAND_DISPLAY");
    m_text = installed("wl-paste") && wayland;
    m_copy = installed("wl-copy") && wayland;
    m_type = m_windows && installed("wtype");
    m_region = m_pictures && installed("slurp");
    m_open = wayland && installed("xdg-open");
    m_terminal = m_windows && installed("xdg-terminal-exec");
    m_reminders = installed("omarchy-reminder");
}

QJsonObject Desktop::failure(const QString &code, const QString &message) {
    return {{"ok", false}, {"error", QJsonObject{{"code", code}, {"message", message}}}};
}

bool Desktop::handles(const QString &name) { return Names.contains(name); }

QJsonArray Desktop::tools() const {
    QJsonArray list;
    if (m_windows)
        list << tool("list_windows",
                     "The windows open on the user's desktop: app, title, workspace, which one has focus, and "
                     "whether each is on screen right now. Use it only when the user asks about their windows or "
                     "screen.",
                     {});
    if (m_pictures)
        list << tool("look_at_desktop",
                     "A picture of the user's screen as it is right now, so you can read what is on it. With no "
                     "window it shows the whole focused screen; with a window id from list_windows it shows just "
                     "that window, which is sharper for reading. Only windows that are on screen can be seen. Use "
                     "it only when the user asks about something on their screen.",
                     m_region ? QJsonObject{{"window", QJsonObject{{"type", "string"}, {"description", "A window id from list_windows"}}},
                                            {"region", QJsonObject{{"type", "boolean"},
                                                                   {"description", "True to have the user drag a box around the part they mean; "
                                                                                   "use it when they say \"this\" or \"this part\""}}}}
                              : QJsonObject{{"window", QJsonObject{{"type", "string"}, {"description", "A window id from list_windows"}}}});
    if (m_text)
        list << tool("read_selection",
                     "The text the user has highlighted with the mouse (selection, the default) or last copied "
                     "(clipboard), exactly as text. Better than a picture when they ask you to check, explain or "
                     "rewrite something they selected. Use it only when the user asks.",
                     {{"source", QJsonObject{{"enum", QJsonArray{"selection", "clipboard"}}}}});
    if (m_windows)
        list << tool("read_terminal",
                     "What is going on in the user's terminal: the folder it is in, the command running there, "
                     "and, when the terminal is running tmux, the last lines on it as text. With no window it "
                     "is the terminal they used last. Use it when they ask about an error or output in their "
                     "terminal; if it can't give the text, look_at_desktop with that window can show it.",
                     {{"window", QJsonObject{{"type", "string"}, {"description", "A window id from list_windows"}}},
                      {"lines", QJsonObject{{"type", "integer"}, {"description", "How many lines back, default 200, at most 1000"}}}});
    const QJsonObject string{{"type", "string"}};
    const QJsonObject window{{"type", "string"}, {"description", "A window id from list_windows"}};
    const QJsonObject workspace{{"type", "integer"}, {"description", "1 to 10"}};
    if (m_copy)
        list << tool("copy_text",
                     "Put text on the user's clipboard, ready for them to paste: a rewrite, a command, a fixed "
                     "line. The user is asked first.",
                     {{"text", string}});
    if (m_type)
        list << tool("type_text",
                     "Type text into a window as if on the keyboard, at its cursor. Give the window; it is focused "
                     "first. A line break in the text presses Enter, which can send a message or run a command, "
                     "so leave it out unless that is wanted. The user is asked first.",
                     {{"text", string}, {"window", window}});
    if (m_windows) {
        list << tool("manage_window",
                     "Focus a window, close it, or move it to another workspace. The user is asked first.",
                     {{"action", QJsonObject{{"enum", QJsonArray{"focus", "close", "move_to_workspace"}}}},
                      {"window", window}, {"workspace", workspace}});
        list << tool("switch_workspace", "Show another workspace. The user is asked first.", {{"workspace", workspace}});
    }
    if (m_open) {
        list << tool("open_on_desktop",
                     "Open one thing for the user: a web link (url), a file in their home folder (file), or an "
                     "installed app by name (app; find_apps has the names). The user is asked first.",
                     {{"url", string}, {"file", string}, {"app", string}});
        list << tool("find_apps", "The apps installed on this computer, by name. Give a query to keep only names containing it.",
                     {{"query", string}});
    }
    if (m_terminal)
        list << tool("open_terminal",
                     "Open a new terminal window in a folder, and optionally start a command in it, such as "
                     "claude 'add a dark mode toggle to the settings page' to hand a coding job to Claude Code "
                     "there. The command runs in bash, so quote it as you would on a command line; the terminal "
                     "stays open with a shell when it ends. The folder can be a path or just a folder's name: "
                     "when it isn't found, the closest folders by that name come back to pick from. Returns the "
                     "new window's id, for type_text. The user is asked first.",
                     {{"folder", QJsonObject{{"type", "string"}, {"description", "A folder in the home folder: ~/Work/app, Work/app, or a name such as app"}}},
                      {"command", QJsonObject{{"type", "string"}, {"description", "Optional command to run there"}}}});
    if (m_windows)
        list << tool("wait",
                     "Wait a few seconds, so an app that was just opened or started has time to be ready before "
                     "you type into it or look at it.",
                     {{"seconds", QJsonObject{{"type", "number"}, {"description", "0.5 to 20"}}}});
    if (m_reminders) {
        list << tool("set_reminder",
                     "Set a reminder or timer: a desktop notification after some minutes, with a short message.",
                     {{"minutes", QJsonObject{{"type", "integer"}, {"description", "1 to 1440"}}}, {"message", string}});
        list << tool("list_reminders", "The reminders waiting to go off, with the time left on each.", {});
    }
    return list;
}

QString Desktop::confirmKind(const QString &name) {
    return name == "copy_text" ? "clipboard"
         : name == "type_text" ? "typing"
         : name == "manage_window" || name == "switch_workspace" ? "windows"
         : name == "open_on_desktop" ? "opening"
         : name == "open_terminal" ? "terminal"
         : QString();
}

QJsonObject Desktop::describe(const QString &name, const QJsonObject &input) {
    const QString text = input.value("text").toString();
    if (name == "copy_text")
        return {{"summary", QString("Copy %1 characters to your clipboard?").arg(text.size())}, {"detail", text.left(600)}};
    if (name == "type_text")
        return {{"summary", QString("Type %1 characters into a window?").arg(text.size())}, {"detail", text.left(600)}};
    if (name == "switch_workspace")
        return {{"summary", QString("Switch to workspace %1?").arg(input.value("workspace").toInt())}, {"detail", ""}};
    if (name == "manage_window") {
        const QString action = input.value("action").toString();
        return {{"summary", action == "close" ? QString("Close a window?")
                          : action == "move_to_workspace" ? QString("Move a window to workspace %1?").arg(input.value("workspace").toInt())
                          : QString("Bring a window to the front?")},
                {"detail", ""}};
    }
    if (name == "open_terminal") {
        const QString command = input.value("command").toString().trimmed();
        const QString folder = input.value("folder").toString().trimmed();
        return {{"summary", command.isEmpty() ? QString("Open a terminal in %1?").arg(folder)
                                              : QString("Open a terminal in %1 and run this?").arg(folder)},
                {"detail", command.left(600)}};
    }
    const QString target = input.value("url").toString(input.value("file").toString(input.value("app").toString()));
    return {{"summary", "Open this?"}, {"detail", target.left(600)}};
}

QString Desktop::dispatcher(const QString &action, const QString &window, int workspace, const QJsonArray &clients,
                            QString *error) {
    static const QRegularExpression address("^0x[0-9a-f]{4,16}$");
    const bool needsWindow = action != "workspace";
    if (needsWindow) {
        bool found = false;
        for (const auto &client : clients)
            found = found || client.toObject().value("address").toString() == window;
        if (!address.match(window).hasMatch() || !found) {
            *error = "No window has that id. list_windows has the ids.";
            return {};
        }
    }
    if ((action == "workspace" || action == "move_to_workspace") && (workspace < 1 || workspace > 10)) {
        *error = "Workspaces are 1 to 10.";
        return {};
    }
    if (action == "focus")
        return QString("hl.dsp.focus({ window = \"address:%1\" })").arg(window);
    if (action == "close")
        return QString("hl.dsp.window.close({ window = \"address:%1\" })").arg(window);
    if (action == "move_to_workspace")
        return QString("hl.dsp.window.move({ workspace = \"%1\", follow = false, window = \"address:%2\" })")
            .arg(workspace).arg(window);
    if (action == "workspace")
        return QString("hl.dsp.focus({ workspace = \"%1\" })").arg(workspace);
    *error = "The actions are focus, close and move_to_workspace.";
    return {};
}

QString Desktop::resolveFolder(const QString &given, const QString &home, QStringList *closest) {
    QString path = given.trimmed();
    if (path.isEmpty() || path == "~")
        return QDir(home).canonicalPath();
    if (path.startsWith("~/"))
        path = home + path.mid(1);
    else if (!QDir::isAbsolutePath(path))
        path = home + "/" + path;
    const QString canonical = QFileInfo(path).canonicalFilePath();
    const QString root = QDir(home).canonicalPath();
    if (!canonical.isEmpty() && QFileInfo(canonical).isDir() && (canonical == root || canonical.startsWith(root + "/")))
        return canonical;
    if (closest)
        *closest = foldersNamed(root, QFileInfo(QDir::cleanPath(path)).fileName());
    return {};
}

QStringList Desktop::foldersNamed(const QString &root, const QString &name, int depth) {
    QStringList found;
    if (name.isEmpty())
        return found;
    // Breadth first, so the shallower (likelier) folders come first; hidden
    // folders and dependency trees are skipped, and the walk is bounded.
    QStringList level{root};
    int visited = 0;
    for (int d = 0; d < depth && !level.isEmpty() && found.size() < 8; ++d) {
        QStringList next;
        for (const QString &directory : level) {
            for (const QString &entry : QDir(directory).entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
                if (++visited > 20000 || found.size() >= 8)
                    break;
                if (entry.startsWith('.') || entry == "node_modules" || entry == "target" || entry == "build")
                    continue;
                const QString child = directory + "/" + entry;
                if (entry.compare(name, Qt::CaseInsensitive) == 0)
                    found << child;
                next << child;
            }
        }
        level = next;
    }
    for (QString &path : found)
        path.replace(0, root.size(), "~");
    return found;
}

QStringList Desktop::terminalArguments(const QString &folder, const QString &command) {
    QStringList arguments{"--", "xdg-terminal-exec", "--dir=" + folder};
    // An interactive shell, so the user's PATH (mise, ~/.local/bin) is set,
    // and a shell left behind when the command ends.
    if (!command.isEmpty())
        arguments << "bash" << "-ic" << command + "\nexec \"${SHELL:-bash}\"";
    return arguments;
}

QStringList Desktop::appDirectories() {
    return {QDir::homePath() + "/.local/share/applications", "/usr/local/share/applications", "/usr/share/applications",
            QDir::homePath() + "/.local/share/flatpak/exports/share/applications",
            "/var/lib/flatpak/exports/share/applications"};
}

QJsonArray Desktop::appsIn(const QStringList &directories) {
    QJsonArray apps;
    QSet<QString> seen;
    for (const QString &directory : directories) {
        for (const QString &entry : QDir(directory).entryList({"*.desktop"}, QDir::Files, QDir::Name)) {
            if (seen.contains(entry))
                continue; // an earlier folder's entry overrides a later one
            seen << entry;
            QFile file(directory + "/" + entry);
            if (!file.open(QIODevice::ReadOnly))
                continue;
            QString name;
            bool hidden = false, application = false, main = false;
            for (const QByteArray &raw : file.read(16384).split('\n')) {
                const QString line = QString::fromUtf8(raw).trimmed();
                if (line.startsWith('['))
                    main = line == "[Desktop Entry]";
                else if (!main)
                    continue;
                else if (line.startsWith("Name=") && name.isEmpty())
                    name = line.mid(5).trimmed();
                else if (line == "NoDisplay=true" || line == "Hidden=true")
                    hidden = true;
                else if (line == "Type=Application")
                    application = true;
            }
            if (application && !hidden && !name.isEmpty())
                apps << QJsonObject{{"name", name}, {"id", entry}};
        }
    }
    return apps;
}

QString Desktop::appFor(const QJsonArray &apps, const QString &name) {
    const QString wanted = name.trimmed();
    QStringList partial;
    for (const auto &value : apps) {
        const QJsonObject app = value.toObject();
        if (app.value("name").toString().compare(wanted, Qt::CaseInsensitive) == 0)
            return app.value("id").toString();
        if (!wanted.isEmpty() && app.value("name").toString().contains(wanted, Qt::CaseInsensitive))
            partial << app.value("id").toString();
    }
    return partial.size() == 1 ? partial.first() : QString();
}

QJsonObject Desktop::windowsFrom(const QJsonArray &clients, const QJsonArray &monitors) {
    const QSet<int> visible = showing(monitors);
    QJsonArray windows;
    for (const auto &value : clients) {
        const QJsonObject client = value.toObject();
        if (!client.value("mapped").toBool(true))
            continue;
        windows << QJsonObject{{"id", client.value("address").toString()},
                               {"app", client.value("class").toString()},
                               {"title", client.value("title").toString()},
                               {"workspace", client.value("workspace").toObject().value("name").toString()},
                               {"on_screen", onScreen(client, visible)},
                               {"focused", client.value("focusHistoryID").toInt(-1) == 0}};
    }
    QJsonArray screens;
    for (const auto &value : monitors) {
        const QJsonObject monitor = value.toObject();
        screens << QJsonObject{{"name", monitor.value("name").toString()},
                               {"workspace", monitor.value("activeWorkspace").toObject().value("name").toString()},
                               {"focused", monitor.value("focused").toBool()}};
    }
    return {{"windows", windows}, {"screens", screens}};
}

QStringList Desktop::grimArguments(const QJsonArray &clients, const QJsonArray &monitors, const QString &window,
                                   QString *what, QString *error) {
    if (window.isEmpty()) {
        QJsonObject screen = monitors.at(0).toObject();
        for (const auto &value : monitors)
            if (value.toObject().value("focused").toBool())
                screen = value.toObject();
        const QString name = screen.value("name").toString();
        if (name.isEmpty()) {
            *error = "No screen was found.";
            return {};
        }
        *what = "screen " + name;
        return {"-o", name, "-"};
    }
    for (const auto &value : clients) {
        const QJsonObject client = value.toObject();
        if (client.value("address").toString() != window)
            continue;
        if (!onScreen(client, showing(monitors))) {
            *error = QString("That window is on workspace %1, which isn't on screen right now. Only what is showing "
                             "can be seen; ask the user to switch to it.")
                         .arg(client.value("workspace").toObject().value("name").toString());
            return {};
        }
        const QJsonArray at = client.value("at").toArray(), size = client.value("size").toArray();
        if (size.at(0).toInt() <= 0 || size.at(1).toInt() <= 0) {
            *error = "That window has no size.";
            return {};
        }
        *what = QString("window %1: %2").arg(client.value("class").toString(), client.value("title").toString());
        return {"-g", QString("%1,%2 %3x%4").arg(at.at(0).toInt()).arg(at.at(1).toInt())
                          .arg(size.at(0).toInt()).arg(size.at(1).toInt()), "-"};
    }
    *error = "No window has that id. list_windows has the ids.";
    return {};
}

QByteArray Desktop::fitForModel(const QByteArray &png, QSize *size) {
    QImage image = QImage::fromData(png);
    if (image.isNull())
        return {};
    if (qMax(image.width(), image.height()) > MaxEdge)
        image = image.scaled(MaxEdge, MaxEdge, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    if (size)
        *size = image.size();
    QByteArray fitted;
    QBuffer buffer(&fitted);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return fitted;
}

void Desktop::run(const QString &program, const QStringList &arguments, Output done, const QByteArray &input,
                  int timeoutMs) {
    auto *process = new QProcess(this);
    // None of these should take long; one that hangs is stopped.
    auto *limit = new QTimer(process);
    limit->setSingleShot(true);
    connect(limit, &QTimer::timeout, process, &QProcess::kill);
    connect(process, &QProcess::finished, this, [process, done](int code, QProcess::ExitStatus status) {
        process->deleteLater();
        done(status == QProcess::NormalExit && code == 0, process->readAllStandardOutput());
    });
    connect(process, &QProcess::errorOccurred, this, [process, done](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return; // anything else also ends in finished()
        process->deleteLater();
        done(false, {});
    });
    process->start(program, arguments);
    if (!input.isEmpty())
        process->write(input);
    process->closeWriteChannel();
    limit->start(timeoutMs);
}

void Desktop::hyprland(std::function<void(const QJsonObject &, const QJsonArray &, const QJsonArray &)> done) {
    run("hyprctl", {"-j", "clients"}, [this, done](bool ok, const QByteArray &output) {
        const QJsonDocument clients = QJsonDocument::fromJson(output);
        if (!ok || !clients.isArray())
            return done(failure("not_supported", "Hyprland didn't list its windows."), {}, {});
        run("hyprctl", {"-j", "monitors"}, [done, clients](bool ok, const QByteArray &output) {
            const QJsonDocument monitors = QJsonDocument::fromJson(output);
            if (!ok || !monitors.isArray())
                return done(failure("not_supported", "Hyprland didn't list its screens."), {}, {});
            done({}, clients.array(), monitors.array());
        });
    });
}

void Desktop::call(const QString &name, const QJsonObject &input, Reply reply) {
    bool offered = false;
    for (const auto &tool : tools())
        offered = offered || tool.toObject().value("name").toString() == name;
    if (!offered)
        return reply(failure("not_supported", "That isn't available on this desktop."));

    if (name == "list_windows") {
        hyprland([reply](const QJsonObject &failed, const QJsonArray &clients, const QJsonArray &monitors) {
            reply(failed.isEmpty() ? QJsonObject{{"ok", true}, {"data", windowsFrom(clients, monitors)}} : failed);
        });
        return;
    }

    if (name == "read_terminal") {
        const QString window = input.value("window").toString();
        const int lines = qBound(10, input.value("lines").toInt(200), 1000);
        hyprland([this, reply, window, lines](const QJsonObject &failed, const QJsonArray &clients, const QJsonArray &) {
            if (!failed.isEmpty())
                return reply(failed);
            const QJsonObject client = Terminal::pick(clients, window);
            if (client.isEmpty())
                return reply(failure("bad_args", window.isEmpty() ? "No terminal window is open."
                                                                  : "No window has that id. list_windows has the ids."));
            QJsonObject data{{"window", client.value("address")}, {"app", client.value("class")},
                             {"title", client.value("title").toString().left(200)}};
            const QJsonObject running = Terminal::inspect(qint64(client.value("pid").toDouble()));
            for (const QString key : {"command", "cwd", "at_prompt"})
                if (running.contains(key))
                    data[key] = running.value(key);
            const auto withoutText = [reply](QJsonObject data) {
                data["text_available"] = false;
                data["note"] = "This terminal can't hand over its text. look_at_desktop with this window shows what "
                               "is on it; text comes through when the terminal runs tmux, or when the user pipes "
                               "output to `wexxy ask`.";
                reply({{"ok", true}, {"data", data}});
            };
            if (!running.value("tmux").toBool() || !installed("tmux"))
                return withoutText(data);
            // The pane this tmux client is showing, then its last lines.
            const qint64 clientPid = qint64(running.value("foreground_pid").toDouble());
            run("tmux", {"list-clients", "-F", "#{client_pid}\t#{pane_id}\t#{pane_current_path}\t#{pane_current_command}"},
                [this, reply, data, clientPid, lines, withoutText](bool ok, const QByteArray &output) mutable {
                QString pane;
                for (const QByteArray &line : output.split('\n')) {
                    const QList<QByteArray> cells = line.split('\t');
                    if (ok && cells.size() >= 4 && cells[0].toLongLong() == clientPid) {
                        pane = QString::fromUtf8(cells[1]);
                        data["cwd"] = QString::fromUtf8(cells[2]);
                        data["command"] = QString::fromUtf8(cells[3]);
                    }
                }
                static const QRegularExpression paneId("^%\\d+$");
                if (!paneId.match(pane).hasMatch())
                    return withoutText(data);
                run("tmux", {"capture-pane", "-p", "-J", "-S", QString::number(-lines), "-t", pane},
                    [reply, data, withoutText](bool captured, const QByteArray &screen) mutable {
                    if (!captured)
                        return withoutText(data);
                    const QString text = QString::fromUtf8(screen).trimmed();
                    data["text_available"] = true;
                    // The end is what matters in a terminal.
                    data["text"] = text.right(MaxText);
                    data["truncated"] = text.size() > MaxText;
                    reply({{"ok", true}, {"data", data}});
                });
            });
        });
        return;
    }

    if (name == "look_at_desktop" && input.value("region").toBool() && m_region) {
        // The user drags a box; slurp prints it the way grim takes it.
        run("slurp", {}, [this, reply](bool ok, const QByteArray &output) {
            const QString box = QString::fromUtf8(output).trimmed();
            static const QRegularExpression shape(R"(^-?\d+,-?\d+ \d+x\d+$)");
            if (!ok || !shape.match(box).hasMatch())
                return reply(failure("cancelled", "The user didn't pick an area."));
            capture({"-g", box, "-"}, "the area the user picked", reply);
        }, {}, 45000);
        return;
    }

    if (name == "look_at_desktop") {
        const QString window = input.value("window").toString();
        hyprland([this, reply, window](const QJsonObject &failed, const QJsonArray &clients, const QJsonArray &monitors) {
            if (!failed.isEmpty())
                return reply(failed);
            QString what, error;
            const QStringList arguments = grimArguments(clients, monitors, window, &what, &error);
            if (arguments.isEmpty())
                return reply(failure("bad_args", error));
            capture(arguments, what, reply);
        });
        return;
    }

    if (name == "copy_text" || name == "type_text") {
        const QString text = input.value("text").toString();
        if (text.isEmpty() || text.size() > 8000)
            return reply(failure("bad_args", "Give between 1 and 8000 characters of text."));
        if (name == "copy_text") {
            run("wl-copy", {}, [reply, text](bool ok, const QByteArray &) {
                reply(ok ? QJsonObject{{"ok", true}, {"data", QJsonObject{{"copied_characters", int(text.size())}}}}
                         : failure("internal", "The clipboard didn't take it."));
            }, text.toUtf8());
            return;
        }
        const QString window = input.value("window").toString();
        hyprland([this, reply, text, window](const QJsonObject &failed, const QJsonArray &clients, const QJsonArray &) {
            if (!failed.isEmpty())
                return reply(failed);
            QString error;
            const QString focus = dispatcher("focus", window, 0, clients, &error);
            if (focus.isEmpty())
                return reply(failure("bad_args", "Say which window to type into. " + error));
            for (const auto &client : clients)
                if (client.toObject().value("address").toString() == window
                    && client.toObject().value("class").toString() == "wexxy")
                    return reply(failure("bad_args", "That is Wexxy's own window."));
            run("hyprctl", {"dispatch", focus}, [this, reply, text](bool ok, const QByteArray &) {
                if (!ok)
                    return reply(failure("internal", "That window couldn't be focused."));
                // A moment for the focus to land before the keys go out.
                QTimer::singleShot(200, this, [this, reply, text] {
                    run("wtype", {"-"}, [reply, text](bool typed, const QByteArray &) {
                        reply(typed ? QJsonObject{{"ok", true}, {"data", QJsonObject{{"typed_characters", int(text.size())}}}}
                                    : failure("internal", "The text couldn't be typed."));
                    }, text.toUtf8(), 30000);
                });
            });
        });
        return;
    }

    if (name == "manage_window" || name == "switch_workspace") {
        const QString action = name == "switch_workspace" ? QString("workspace") : input.value("action").toString();
        const QString window = input.value("window").toString();
        const int workspace = input.value("workspace").toInt();
        hyprland([this, reply, action, window, workspace](const QJsonObject &failed, const QJsonArray &clients, const QJsonArray &) {
            if (!failed.isEmpty())
                return reply(failed);
            QString error;
            const QString lua = dispatcher(action, window, workspace, clients, &error);
            if (lua.isEmpty())
                return reply(failure("bad_args", error));
            run("hyprctl", {"dispatch", lua}, [reply, action](bool ok, const QByteArray &output) {
                reply(ok ? QJsonObject{{"ok", true}, {"data", QJsonObject{{"done", action}}}}
                         : failure("internal", "Hyprland refused: " + QString::fromUtf8(output).trimmed().left(200)));
            });
        });
        return;
    }

    if (name == "wait") {
        const int ms = int(qBound(0.5, input.value("seconds").toDouble(2), 20.0) * 1000);
        QTimer::singleShot(ms, this, [reply, ms] {
            reply({{"ok", true}, {"data", QJsonObject{{"waited_seconds", ms / 1000.0}}}});
        });
        return;
    }

    if (name == "open_terminal") {
        QStringList closest;
        const QString folder = resolveFolder(input.value("folder").toString(), QDir::homePath(), &closest);
        if (folder.isEmpty()) {
            QJsonObject error = failure("not_found", closest.isEmpty()
                ? "No folder by that name in the home folder. Ask the user where it is."
                : "That folder isn't there. These have that name; use one if it is clearly the one meant, otherwise ask.");
            if (!closest.isEmpty())
                error["data"] = QJsonObject{{"closest", QJsonArray::fromStringList(closest)}};
            return reply(error);
        }
        const QString command = input.value("command").toString().trimmed();
        if (command.size() > 4000)
            return reply(failure("bad_args", "The command is too long."));
        // The terminals open now, so the new one can be told apart.
        hyprland([this, reply, folder, command](const QJsonObject &failed, const QJsonArray &clients, const QJsonArray &) {
            if (!failed.isEmpty())
                return reply(failed);
            QSet<QString> before;
            for (const auto &client : clients)
                before << client.toObject().value("address").toString();
            const QString launcher = installed("uwsm-app") ? "uwsm-app" : "xdg-terminal-exec";
            QStringList arguments = terminalArguments(folder, command);
            if (launcher != "uwsm-app")
                arguments = arguments.mid(2);
            if (!QProcess::startDetached(launcher, arguments))
                return reply(failure("internal", "The terminal couldn't be started."));
            QString shown = folder;
            shown.replace(0, QDir::homePath().size(), "~");
            awaitWindow(before, 0, [reply, shown, command](const QJsonObject &window) {
                QJsonObject data{{"folder", shown}, {"command", command}};
                if (window.isEmpty())
                    data["note"] = "The terminal was started but its window hasn't shown up yet; list_windows will find it.";
                else
                    data["window"] = window.value("address");
                reply({{"ok", true}, {"data", data}});
            });
        });
        return;
    }

    if (name == "find_apps") {
        const QString query = input.value("query").toString().trimmed();
        QJsonArray names;
        bool more = false;
        for (const auto &app : appsIn(appDirectories())) {
            const QString appName = app.toObject().value("name").toString();
            if (!query.isEmpty() && !appName.contains(query, Qt::CaseInsensitive))
                continue;
            if (names.size() >= 60) {
                more = true;
                break;
            }
            names << appName;
        }
        QJsonObject data{{"apps", names}};
        if (more)
            data["note"] = "There are more than fit here. Give a query to narrow it down.";
        return reply({{"ok", true}, {"data", data}});
    }

    if (name == "open_on_desktop") {
        QString program = "xdg-open", target, opened;
        if (input.contains("url")) {
            const QUrl url(input.value("url").toString().trimmed(), QUrl::StrictMode);
            if (!url.isValid() || (url.scheme() != "https" && url.scheme() != "http") || url.host().isEmpty())
                return reply(failure("bad_args", "Links must start with https:// or http://."));
            target = opened = url.toString();
        } else if (input.contains("file")) {
            const QString path = QFileInfo(input.value("file").toString().trimmed()).canonicalFilePath();
            if (path.isEmpty() || !path.startsWith(QDir::homePath() + "/"))
                return reply(failure("bad_args", "That isn't a file in the user's home folder."));
            target = opened = path;
        } else {
            const QString id = appFor(appsIn(appDirectories()), input.value("app").toString());
            if (id.isEmpty())
                return reply(failure("bad_args", "No single installed app has that name. find_apps has the names."));
            program = installed("gtk-launch") ? "gtk-launch" : "xdg-open";
            target = id;
            opened = input.value("app").toString();
        }
        return reply(QProcess::startDetached(program, {target})
                         ? QJsonObject{{"ok", true}, {"data", QJsonObject{{"opened", opened}}}}
                         : failure("internal", "It couldn't be opened."));
    }

    if (name == "set_reminder") {
        const int minutes = input.value("minutes").toInt();
        const QString message = input.value("message").toString().simplified().left(120);
        if (minutes < 1 || minutes > 1440)
            return reply(failure("bad_args", "Reminders are 1 to 1440 minutes away."));
        QStringList arguments{QString::number(minutes)};
        if (!message.isEmpty())
            arguments << message;
        run("omarchy-reminder", arguments, [reply, minutes, message](bool ok, const QByteArray &) {
            reply(ok ? QJsonObject{{"ok", true}, {"data", QJsonObject{{"minutes", minutes}, {"message", message}}}}
                     : failure("internal", "The reminder couldn't be set."));
        });
        return;
    }
    if (name == "list_reminders") {
        run("omarchy-reminder", {"show", "--json"}, [reply](bool ok, const QByteArray &output) {
            const QJsonObject shown = QJsonDocument::fromJson(output).object();
            if (!ok || !shown.contains("reminders"))
                return reply(failure("internal", "The reminders couldn't be listed."));
            QJsonArray reminders;
            for (const auto &value : shown.value("reminders").toArray()) {
                const QJsonObject one = value.toObject();
                reminders << QJsonObject{{"message", one.value("label")}, {"remaining", one.value("remaining")},
                                         {"at", one.value("atTime")}};
            }
            reply({{"ok", true}, {"data", QJsonObject{{"reminders", reminders}}}});
        });
        return;
    }

    // read_selection
    const bool clipboard = input.value("source").toString() == "clipboard";
    QStringList arguments{"--no-newline"};
    if (!clipboard)
        arguments.prepend("--primary");
    run("wl-paste", arguments, [reply, clipboard](bool ok, const QByteArray &output) {
        if (!ok || output.isEmpty())
            return reply(failure("empty", clipboard ? "Nothing has been copied." : "No text is highlighted."));
        if (output.left(4096).contains('\0'))
            return reply(failure("not_text", clipboard ? "What was copied isn't text." : "The selection isn't text."));
        // Say so when the text is cut, so he never passes a part off as the whole.
        const QString text = QString::fromUtf8(output);
        reply({{"ok", true},
               {"data", QJsonObject{{"source", clipboard ? "clipboard" : "selection"},
                                    {"text", text.left(MaxText)},
                                    {"characters", int(text.size())},
                                    {"truncated", text.size() > MaxText}}}});
    });
}

void Desktop::awaitWindow(const QSet<QString> &before, int tries, std::function<void(const QJsonObject &)> found) {
    QTimer::singleShot(300, this, [this, before, tries, found] {
        hyprland([this, before, tries, found](const QJsonObject &failed, const QJsonArray &clients, const QJsonArray &) {
            for (const auto &value : clients) {
                const QJsonObject client = value.toObject();
                if (!before.contains(client.value("address").toString())
                    && Terminal::isTerminal(client.value("class").toString()))
                    return found(client);
            }
            if (!failed.isEmpty() || tries >= 20)
                return found({});
            awaitWindow(before, tries + 1, found);
        });
    });
}

void Desktop::capture(const QStringList &grimArguments, const QString &what, Reply reply) {
    run("grim", grimArguments, [reply, what](bool ok, const QByteArray &output) {
        QSize size;
        const QByteArray png = ok ? fitForModel(output, &size) : QByteArray();
        if (png.isEmpty())
            return reply(failure("internal", "The screen couldn't be captured."));
        reply({{"ok", true},
               {"data", QJsonObject{{"showing", what}, {"width", size.width()}, {"height", size.height()}}},
               {"image_png_base64", QString::fromLatin1(png.toBase64())}});
    });
}
