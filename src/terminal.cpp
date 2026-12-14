#include "terminal.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

namespace Terminal {

namespace {

// The fields of /proc/<pid>/stat after the name, which is in brackets and
// may itself hold spaces and brackets: state, ppid, pgrp, session, tty,
// tpgid, ...
QStringList statFields(const QString &proc, qint64 pid, QString *name = nullptr) {
    QFile file(QString("%1/%2/stat").arg(proc).arg(pid));
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const QString text = QString::fromUtf8(file.readAll());
    const int open = text.indexOf('('), close = text.lastIndexOf(')');
    if (open < 0 || close < open)
        return {};
    if (name)
        *name = text.mid(open + 1, close - open - 1);
    return text.mid(close + 1).split(' ', Qt::SkipEmptyParts);
}

}

bool isTerminal(const QString &windowClass) {
    static const QStringList known{"foot", "footclient", "alacritty", "kitty", "com.mitchellh.ghostty", "ghostty",
                                   "org.wezfurlong.wezterm", "wezterm", "xterm", "konsole", "org.kde.konsole",
                                   "gnome-terminal", "org.gnome.ptyxis", "st"};
    return known.contains(windowClass.toLower());
}

QJsonObject pick(const QJsonArray &clients, const QString &window) {
    QJsonObject best;
    for (const auto &value : clients) {
        const QJsonObject client = value.toObject();
        if (!client.value("mapped").toBool(true))
            continue;
        if (!window.isEmpty()) {
            if (client.value("address").toString() == window)
                return client;
            continue;
        }
        // focusHistoryID counts up from 0, the window with focus now.
        if (isTerminal(client.value("class").toString())
            && (best.isEmpty() || client.value("focusHistoryID").toInt() < best.value("focusHistoryID").toInt()))
            best = client;
    }
    return best;
}

QJsonObject inspect(qint64 pid, const QString &proc) {
    // The shell is the terminal's child that has a terminal of its own.
    qint64 shell = 0;
    int shells = 0;
    for (const QString &entry : QDir(proc).entryList({"[0-9]*"}, QDir::Dirs)) {
        const QStringList fields = statFields(proc, entry.toLongLong());
        if (fields.size() > 5 && fields[1].toLongLong() == pid && fields[4].toLongLong() != 0) {
            shell = entry.toLongLong();
            ++shells;
        }
    }
    if (shells != 1)
        return {};
    // What has the keyboard there is the terminal's foreground group.
    const qint64 group = statFields(proc, shell).value(5).toLongLong();
    QString name;
    const qint64 front = group > 0 && !statFields(proc, group, &name).isEmpty() ? group : shell;
    if (front == shell)
        statFields(proc, shell, &name);
    QFile commandLine(QString("%1/%2/cmdline").arg(proc).arg(front));
    QString command = name;
    if (commandLine.open(QIODevice::ReadOnly)) {
        const QString text = QString::fromUtf8(commandLine.readAll().replace('\0', ' ')).trimmed();
        if (!text.isEmpty())
            command = text;
    }
    QString cwd = QFileInfo(QString("%1/%2/cwd").arg(proc).arg(front)).symLinkTarget();
    if (cwd.isEmpty())
        cwd = QFileInfo(QString("%1/%2/cwd").arg(proc).arg(shell)).symLinkTarget();
    return {{"command", command.left(300)}, {"cwd", cwd}, {"foreground_pid", front},
            {"at_prompt", front == shell}, {"tmux", name.startsWith("tmux")}};
}

}
