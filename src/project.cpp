#include "project.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>

namespace {

const QStringList Names{"project_files", "project_read", "project_search", "project_edit", "project_run"};

QJsonObject tool(const QString &name, const QString &description, const QJsonObject &properties,
                 const QStringList &required, const QString &tier = "read") {
    return {{"name", name},
            {"description", description},
            {"tier", tier},
            {"input_schema", QJsonObject{{"type", "object"},
                                         {"properties", properties},
                                         {"required", QJsonArray::fromStringList(required)}}}};
}

// The output of a short helper (git, grep) run in the project; empty if it
// failed or took too long.
QByteArray runIn(const QString &directory, const QString &program, const QStringList &arguments, bool *ok = nullptr) {
    QProcess process;
    process.setWorkingDirectory(directory);
    process.start(program, arguments);
    const bool finished = process.waitForFinished(8000);
    if (!finished)
        process.kill();
    if (ok)
        *ok = finished && process.exitStatus() == QProcess::NormalExit;
    return finished ? process.readAllStandardOutput() : QByteArray();
}

}

Project::Project(bool persist, QObject *parent) : QObject(parent), m_persist(persist) {
    if (!persist)
        return;
    QSettings settings("wexxy", "wexxy");
    const QString saved = settings.value("project/root").toString();
    if (!saved.isEmpty() && QFileInfo(saved).isDir()) {
        m_root = saved;
        m_commands = settings.value("project/commands").toStringList();
    }
}

QJsonObject Project::failure(const QString &code, const QString &message) {
    return {{"ok", false}, {"error", QJsonObject{{"code", code}, {"message", message}}}};
}

bool Project::handles(const QString &name) { return Names.contains(name); }

bool Project::setRoot(const QString &path, QString *error) {
    QString root;
    if (!path.trimmed().isEmpty()) {
        const QFileInfo info(path.trimmed());
        root = info.canonicalFilePath();
        if (!info.isAbsolute() || root.isEmpty() || !info.isDir()) {
            if (error)
                *error = "That isn't a folder: " + path.trimmed();
            return false;
        }
        // A whole home folder, or the system, is not a project.
        if (root == QDir::homePath() || !(root.startsWith(QDir::homePath() + "/") || root.startsWith("/tmp/"))) {
            if (error)
                *error = "Pick one project's folder inside your home folder, not all of it.";
            return false;
        }
    }
    if (root == m_root)
        return true;
    m_root = root;
    m_commands.clear();
    if (m_persist) {
        QSettings settings("wexxy", "wexxy");
        settings.setValue("project/root", m_root);
        settings.remove("project/commands");
    }
    emit changed();
    return true;
}

bool Project::allowCommand(const QString &command, QString *error) {
    const QString clean = command.simplified();
    const auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    if (m_root.isEmpty())
        return fail("Set a project first: wexxy project PATH");
    if (clean.isEmpty() || clean.size() > 200)
        return fail("Give the command to allow, at most 200 characters.");
    if (m_commands.size() >= 12 && !m_commands.contains(clean))
        return fail("A project can have at most 12 commands.");
    if (!m_commands.contains(clean))
        m_commands << clean;
    if (m_persist)
        QSettings("wexxy", "wexxy").setValue("project/commands", m_commands);
    emit changed();
    return true;
}

bool Project::forgetCommand(const QString &command) {
    if (m_commands.removeAll(command.simplified()) == 0)
        return false;
    if (m_persist)
        QSettings("wexxy", "wexxy").setValue("project/commands", m_commands);
    emit changed();
    return true;
}

bool Project::pathAllowed(const QString &relative) {
    if (relative.isEmpty() || relative.startsWith('/') || relative.contains('\0') || relative.contains('\\'))
        return false;
    const QStringList parts = relative.split('/', Qt::SkipEmptyParts);
    if (parts.isEmpty())
        return false;
    for (const QString &part : parts)
        if (part == ".." || part == ".git")
            return false;
    const QString name = parts.last().toLower();
    static const QStringList templates{".env.example", ".env.sample", ".env.template", ".env.dist"};
    if (name == ".env" || (name.startsWith(".env.") && !templates.contains(name)))
        return false;
    static const QStringList secretNames{".netrc", ".npmrc", ".pypirc", ".htpasswd", "credentials.json", "secrets.json",
                                         "secrets.yaml", "secrets.yml"};
    static const QStringList secretEndings{".pem", ".key", ".p12", ".pfx", ".kdbx", ".keystore", ".jks"};
    if (secretNames.contains(name) || name.startsWith("id_rsa") || name.startsWith("id_ed25519")
        || name.startsWith("id_ecdsa"))
        return false;
    for (const QString &ending : secretEndings)
        if (name.endsWith(ending))
            return false;
    return true;
}

QString Project::resolve(const QString &relative, QString *error) const {
    const auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return QString();
    };
    if (m_root.isEmpty())
        return fail("No project folder has been set.");
    const QString clean = QDir::cleanPath(relative.trimmed());
    if (!pathAllowed(clean))
        return fail("That path can't be used: it leaves the project, is part of git's own folder, or is a file "
                    "that usually holds secrets.");
    const QString path = m_root + "/" + clean;
    // Where it really is, following links: the file itself if it exists,
    // otherwise the nearest folder above it that does.
    QFileInfo info(path);
    while (!info.exists() && info.absolutePath() != info.absoluteFilePath())
        info = QFileInfo(info.absolutePath());
    const QString real = info.canonicalFilePath();
    if (real != m_root && !real.startsWith(m_root + "/"))
        return fail("That path leads outside the project.");
    return path;
}

QStringList Project::files() const {
    QStringList list;
    if (QFileInfo(m_root + "/.git").exists() && !QStandardPaths::findExecutable("git").isEmpty()) {
        // Git knows what belongs to the project and what is ignored.
        bool ok = false;
        const QByteArray output = runIn(m_root, "git", {"ls-files", "-co", "--exclude-standard"}, &ok);
        if (ok) {
            for (const QByteArray &line : output.split('\n'))
                if (!line.isEmpty() && pathAllowed(QString::fromUtf8(line)))
                    list << QString::fromUtf8(line);
            list.sort();
            return list;
        }
    }
    static const QStringList skipped{"node_modules", "build", "target", "dist", "vendor", "__pycache__", "venv"};
    QDirIterator walk(m_root, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (walk.hasNext() && list.size() < 5000) {
        const QString relative = QDir(m_root).relativeFilePath(walk.next());
        bool wanted = pathAllowed(relative);
        for (const QString &part : relative.split('/').mid(0, relative.count('/')))
            wanted = wanted && !part.startsWith('.') && !skipped.contains(part);
        if (wanted)
            list << relative;
    }
    list.sort();
    return list;
}

QJsonArray Project::tools() const {
    if (m_root.isEmpty())
        return {};
    const QJsonObject text{{"type", "string"}};
    const QJsonObject path{{"type", "string"}, {"description", "A path inside the project, such as src/main.cpp"}};
    QJsonArray list;
    list << tool("project_files",
                 "The files in the user's project folder (ones git ignores are left out). Give a query to keep "
                 "only paths containing it.",
                 {{"query", text}}, {});
    list << tool("project_read",
                 "Read a text file in the project, with line numbers. Long files come in pieces: give from_line "
                 "and lines (at most 400) for the part you need.",
                 {{"path", path}, {"from_line", QJsonObject{{"type", "integer"}}}, {"lines", QJsonObject{{"type", "integer"}}}},
                 {"path"});
    list << tool("project_search",
                 "Search the project's files for a regular expression (grep -E). Returns matching lines with "
                 "their file and line number, at most 100.",
                 {{"pattern", text}, {"path", QJsonObject{{"type", "string"}, {"description", "Optional: only under this folder or file"}}}},
                 {"pattern"});
    list << tool("project_edit",
                 "Change one file in the project by replacing old_text with new_text. old_text must be copied "
                 "exactly from the file and occur in it exactly once, so include enough lines around the change. "
                 "To create a new file, give its path, an empty old_text, and the whole content as new_text. The "
                 "user is shown the diff and asked before anything is written; make one edit at a time.",
                 {{"path", path}, {"old_text", text}, {"new_text", text}}, {"path", "old_text", "new_text"}, "control");
    if (!m_commands.isEmpty())
        list << tool("project_run",
                     "Run one of the commands the user has allowed for this project, in the project folder, and "
                     "get its output (the start and the end, if it is long). Use it to build or test after a "
                     "change. Only these exact commands can be run: " + m_commands.join(" | "),
                     {{"command", QJsonObject{{"enum", QJsonArray::fromStringList(m_commands)}}},
                      {"timeout_s", QJsonObject{{"type", "integer"}, {"description", "Default 120, at most 600"}}}},
                     {"command"}, "control");
    return list;
}

void Project::call(const QString &name, const QJsonObject &input, Reply reply) {
    if (m_root.isEmpty())
        return reply(failure("not_supported", "No project folder has been set. The user sets one with: wexxy project PATH"));

    if (name == "project_files") {
        const QString query = input.value("query").toString().trimmed();
        QJsonArray list;
        int matching = 0;
        for (const QString &file : files()) {
            if (!query.isEmpty() && !file.contains(query, Qt::CaseInsensitive))
                continue;
            if (++matching <= MaxFiles)
                list << file;
        }
        return reply({{"ok", true}, {"data", QJsonObject{{"project", QFileInfo(m_root).fileName()}, {"files", list},
                                                         {"matching", matching}, {"truncated", matching > MaxFiles}}}});
    }

    if (name == "project_read") {
        QString error;
        const QString path = resolve(input.value("path").toString(), &error);
        if (path.isEmpty())
            return reply(failure("bad_args", error));
        QFile file(path);
        if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly))
            return reply(failure("bad_args", "The project has no file at that path."));
        if (file.size() > 4 * 1024 * 1024)
            return reply(failure("bad_args", "That file is over 4 MB, too big to read."));
        const QByteArray content = file.readAll();
        if (content.left(4096).contains('\0'))
            return reply(failure("not_text", "That file isn't text."));
        const QStringList lines = QString::fromUtf8(content).split('\n');
        const int from = qBound(1, input.value("from_line").toInt(1), qMax(1, int(lines.size())));
        const int count = qBound(1, input.value("lines").toInt(400), 400);
        QString text;
        int last = from - 1;
        for (int line = from; line < from + count && line <= lines.size() && text.size() < MaxRead; ++line) {
            text += QString("%1\t%2\n").arg(line).arg(lines[line - 1]);
            last = line;
        }
        return reply({{"ok", true}, {"data", QJsonObject{{"path", input.value("path").toString().trimmed()},
                                                         {"from_line", from}, {"to_line", last},
                                                         {"total_lines", int(lines.size())}, {"text", text.left(MaxRead)},
                                                         {"more", last < lines.size()}}}});
    }

    if (name == "project_search") {
        const QString pattern = input.value("pattern").toString();
        if (pattern.isEmpty() || pattern.size() > 300)
            return reply(failure("bad_args", "Give a pattern of 1 to 300 characters."));
        QString under = ".";
        if (!input.value("path").toString().trimmed().isEmpty()) {
            QString error;
            if (resolve(input.value("path").toString(), &error).isEmpty())
                return reply(failure("bad_args", error));
            under = QDir::cleanPath(input.value("path").toString().trimmed());
        }
        const bool git = QFileInfo(m_root + "/.git").exists() && !QStandardPaths::findExecutable("git").isEmpty();
        const QByteArray output = git
            ? runIn(m_root, "git", {"grep", "-nIE", "--untracked", "-e", pattern, "--", under})
            : runIn(m_root, "grep", {"-rnIE", "--exclude-dir=.git", "--exclude-dir=node_modules", "--exclude-dir=build",
                                     "-e", pattern, "--", under});
        static const QRegularExpression hit("^(?:\\./)?([^:]+):(\\d+):(.*)$");
        QJsonArray matches;
        int found = 0;
        for (const QByteArray &line : output.split('\n')) {
            const auto match = hit.match(QString::fromUtf8(line));
            if (!match.hasMatch() || !pathAllowed(match.captured(1)))
                continue;
            if (++found <= 100)
                matches << QJsonObject{{"path", match.captured(1)}, {"line", match.captured(2).toInt()},
                                       {"text", match.captured(3).trimmed().left(200)}};
        }
        return reply({{"ok", true}, {"data", QJsonObject{{"matches", matches}, {"found", found}, {"truncated", found > 100}}}});
    }

    if (name == "project_run") {
        const QString command = input.value("command").toString().simplified();
        if (!m_commands.contains(command))
            return reply(failure("not_allowed", m_commands.isEmpty()
                ? QString("The user hasn't allowed any commands for this project. They add one with: wexxy project allow \"COMMAND\"")
                : "Only these commands can be run here: " + m_commands.join(" | ")));
        auto *process = new QProcess(this);
        auto *timer = new QTimer(process);
        auto *output = new QByteArray;
        auto *timedOut = new bool(false);
        // The project's own tools run with the user's environment, minus
        // anything of Wexxy's: the API key above all.
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        for (const QString &key : environment.keys())
            if (key.startsWith("ANTHROPIC_") || key.startsWith("WEXXY_"))
                environment.remove(key);
        process->setProcessEnvironment(environment);
        process->setWorkingDirectory(m_root);
        process->setProcessChannelMode(QProcess::MergedChannels);
        connect(process, &QProcess::readyRead, process, [process, output] {
            // The start and the end are kept; a failure is usually at the end.
            output->append(process->readAll());
            if (output->size() > MaxOutput * 4)
                output->remove(MaxOutput / 4, output->size() - MaxOutput * 2);
        });
        connect(timer, &QTimer::timeout, process, [process, timedOut] {
            *timedOut = true;
            process->kill();
        });
        const auto finish = [process, output, timedOut, reply, command](int exitCode) {
            QString text = QString::fromUtf8(*output);
            const bool truncated = text.size() > MaxOutput;
            if (truncated)
                text = text.left(MaxOutput / 4) + "\n[... the middle is left out ...]\n" + text.right(MaxOutput * 3 / 4);
            const QJsonObject result{{"ok", true}, {"command", command}, {"exit_code", *timedOut ? -1 : exitCode},
                                     {"output", text}, {"truncated", truncated}, {"timed_out", *timedOut}};
            delete output;
            delete timedOut;
            process->deleteLater();
            reply(result);
        };
        connect(process, &QProcess::finished, process, [finish](int exitCode, QProcess::ExitStatus) { finish(exitCode); });
        connect(process, &QProcess::errorOccurred, process, [finish](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart)
                finish(127);
        });
        timer->setSingleShot(true);
        timer->start(qBound(1, input.value("timeout_s").toInt(120), 600) * 1000);
        process->start("/usr/bin/bash", {"-c", command});
        return;
    }

    reply(failure("not_supported", "The project has no tool by that name."));
}

QJsonObject Project::prepareEdit(const QJsonObject &input, QString *error) const {
    const auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return QJsonObject();
    };
    QString problem;
    const QString relative = QDir::cleanPath(input.value("path").toString().trimmed());
    const QString path = resolve(relative, &problem);
    if (path.isEmpty())
        return fail(problem);
    const QString oldText = input.value("old_text").toString(), newText = input.value("new_text").toString();
    if (newText.size() > 256 * 1024)
        return fail("That is too much text for one edit.");
    const QFileInfo info(path);
    if (oldText.isEmpty()) {
        if (info.exists())
            return fail("That file already exists. To change it, give the old_text to replace.");
        if (newText.isEmpty())
            return fail("Give the new file's content as new_text.");
        return {{"path", relative}, {"before", ""}, {"after", newText}, {"creates", true}};
    }
    QFile file(path);
    if (!info.isFile() || !file.open(QIODevice::ReadOnly))
        return fail("The project has no file at that path.");
    if (file.size() > 4 * 1024 * 1024)
        return fail("That file is over 4 MB, too big to edit.");
    const QByteArray content = file.readAll();
    if (content.left(4096).contains('\0'))
        return fail("That file isn't text.");
    const QString before = QString::fromUtf8(content);
    const int count = before.count(oldText);
    if (count == 0)
        return fail("old_text isn't in the file. Read the file again and copy the text exactly, spaces included.");
    if (count > 1)
        return fail(QString("old_text occurs %1 times in the file. Include more of the lines around the change so "
                            "it is found only once.").arg(count));
    if (oldText == newText)
        return fail("old_text and new_text are the same.");
    QString after = before;
    after.replace(before.indexOf(oldText), oldText.size(), newText);
    return {{"path", relative}, {"before", before}, {"after", after}, {"creates", false}};
}

bool Project::applyEdit(const QJsonObject &edit, QString *error) const {
    const auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    QString problem;
    const QString path = resolve(edit.value("path").toString(), &problem);
    if (path.isEmpty())
        return fail(problem);
    QFile file(path);
    if (edit.value("creates").toBool()) {
        if (QFileInfo::exists(path))
            return fail("The file was created by something else in the meantime.");
        QDir().mkpath(QFileInfo(path).absolutePath());
    } else {
        // What the user approved was a change to the file as it was then.
        if (!file.open(QIODevice::ReadOnly) || QString::fromUtf8(file.readAll()) != edit.value("before").toString())
            return fail("The file changed while the user was deciding. Read it again and redo the edit.");
        file.close();
    }
    const QByteArray content = edit.value("after").toString().toUtf8();
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || file.write(content) != content.size())
        return fail("The file couldn't be written.");
    return true;
}

QVariantList Project::diff(const QString &before, const QString &after, int context) {
    // A text that ends in a line break has no extra, empty line after it.
    const auto linesOf = [](const QString &text) {
        QStringList lines = text.isEmpty() ? QStringList() : text.split('\n');
        if (lines.size() > 1 && lines.last().isEmpty())
            lines.removeLast();
        return lines;
    };
    const QStringList a = linesOf(before), b = linesOf(after);
    // The lines the two share at the start and the end need no comparing.
    int head = 0;
    while (head < a.size() && head < b.size() && a[head] == b[head])
        ++head;
    int tail = 0;
    while (tail < a.size() - head && tail < b.size() - head && a[a.size() - 1 - tail] == b[b.size() - 1 - tail])
        ++tail;
    const int n = a.size() - head - tail, m = b.size() - head - tail;

    // In between, the longest run of lines in common, when the two middles
    // are small enough to compare line by line; otherwise all out, all in.
    QList<QPair<QChar, int>> middle; // marker, index into a (for '-' and ' ') or b (for '+')
    if (qint64(n) * m <= 400000) {
        QList<QList<int>> longest(n + 1, QList<int>(m + 1, 0));
        for (int i = n - 1; i >= 0; --i)
            for (int j = m - 1; j >= 0; --j)
                longest[i][j] = a[head + i] == b[head + j] ? longest[i + 1][j + 1] + 1
                                                           : qMax(longest[i + 1][j], longest[i][j + 1]);
        int i = 0, j = 0;
        while (i < n || j < m) {
            if (i < n && j < m && a[head + i] == b[head + j]) {
                middle << qMakePair(QChar(' '), head + i);
                ++i, ++j;
            } else if (i < n && (j == m || longest[i + 1][j] >= longest[i][j + 1])) {
                // What went out is listed before what came in.
                middle << qMakePair(QChar('-'), head + i++);
            } else {
                middle << qMakePair(QChar('+'), head + j++);
            }
        }
    } else {
        for (int i = 0; i < n; ++i)
            middle << qMakePair(QChar('-'), head + i);
        for (int j = 0; j < m; ++j)
            middle << qMakePair(QChar('+'), head + j);
    }
    if (middle.isEmpty())
        return {};

    // Every line with its marker and its number in the new file (the old
    // one's for a removed line), then only those near a change are kept.
    struct Line { QChar marker; QString text; int number; };
    QList<Line> all;
    for (int i = 0; i < head; ++i)
        all.append({QChar(' '), a[i], i + 1});
    int added = 0, removed = 0;
    for (const auto &entry : middle) {
        if (entry.first == '+') {
            all.append({entry.first, b[entry.second], entry.second + 1});
            ++added;
        } else if (entry.first == '-') {
            all.append({entry.first, a[entry.second], entry.second + 1});
            ++removed;
        } else {
            all.append({entry.first, a[entry.second], entry.second + 1 + added - removed});
        }
    }
    for (int i = 0; i < tail; ++i)
        all.append({QChar(' '), b[b.size() - tail + i], int(b.size()) - tail + i + 1});

    QList<bool> keep(all.size(), false);
    for (int i = 0; i < all.size(); ++i)
        if (all[i].marker != ' ')
            for (int near = qMax(0, i - context); near <= qMin(int(all.size()) - 1, i + context); ++near)
                keep[near] = true;
    QVariantList rows;
    bool gap = false;
    for (int i = 0; i < all.size(); ++i) {
        if (!keep[i]) {
            gap = !rows.isEmpty();
            continue;
        }
        if (gap)
            rows << QVariant(QStringList{"…", "", ""});
        gap = false;
        rows << QVariant(QStringList{QString(all[i].marker), all[i].text, QString::number(all[i].number)});
    }
    return rows;
}

QString Project::diffText(const QVariantList &rows, int limit) {
    QStringList lines;
    for (const auto &row : rows) {
        const QStringList cells = row.toStringList();
        if (lines.size() >= limit) {
            lines << QString("… and %1 more lines").arg(rows.size() - limit);
            break;
        }
        lines << cells.value(0) + " " + cells.value(1);
    }
    return lines.join('\n');
}
