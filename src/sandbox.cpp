#include "sandbox.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTimer>

Sandbox::Sandbox(const QString &directory, QObject *parent)
    : QObject(parent),
      m_directory(directory.isEmpty()
                      ? QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/wexxy/sandbox"
                      : directory) {
    m_bwrap = QStandardPaths::findExecutable("bwrap");
    if (m_bwrap.isEmpty()) {
        m_problem = tr("Running commands needs bubblewrap, and it isn't installed.");
        return;
    }
    // Only ever our own scratch folder: it is created here and emptied here.
    QDir work(m_directory);
    if (work.exists() && m_directory.endsWith("/sandbox"))
        work.removeRecursively();
    if (!QDir().mkpath(m_directory))
        m_problem = tr("Can't create the sandbox folder %1.").arg(m_directory);
}

QStringList Sandbox::arguments(const QString &workDirectory, const QString &command) {
    return {
        // A new session and every namespace unshared: no network, no sight
        // of other processes, and no way to type into the terminal.
        "--unshare-all", "--new-session", "--die-with-parent",
        // The system, read-only, and nothing from /home, /etc, or /run
        // beyond what programs need to start.
        "--ro-bind", "/usr", "/usr",
        "--symlink", "usr/bin", "/bin",
        "--symlink", "usr/bin", "/sbin",
        "--symlink", "usr/lib", "/lib",
        "--symlink", "usr/lib", "/lib64",
        "--ro-bind-try", "/etc/ld.so.cache", "/etc/ld.so.cache",
        "--proc", "/proc",
        "--dev", "/dev",
        "--tmpfs", "/tmp",
        "--bind", workDirectory, "/work",
        "--chdir", "/work",
        // A clean environment, so nothing of Wexxy's (the API key above
        // all) is visible inside.
        "--clearenv",
        "--setenv", "PATH", "/usr/bin",
        "--setenv", "HOME", "/work",
        "--setenv", "LANG", "C.UTF-8",
        "--hostname", "wexxy-sandbox",
        // No file over 50 MB and no more than 2 GB of memory.
        "/usr/bin/bash", "-c", "ulimit -f 51200 -v 2097152; " + command,
    };
}

QString Sandbox::place(const QString &name, const QByteArray &content) {
    const QString safe = QFileInfo(name).fileName();
    if (!m_problem.isEmpty() || safe.isEmpty() || safe.startsWith('.'))
        return {};
    QFile file(m_directory + "/" + safe);
    if (!file.open(QIODevice::WriteOnly) || file.write(content) != content.size())
        return {};
    return "/work/" + safe;
}

void Sandbox::run(const QString &command, int timeoutSeconds, Reply reply) {
    if (!m_problem.isEmpty())
        return reply({{"ok", false}, {"error", QJsonObject{{"code", "not_supported"}, {"message", m_problem}}}});
    if (command.trimmed().isEmpty() || command.size() > 8000)
        return reply({{"ok", false}, {"error", QJsonObject{{"code", "bad_args"}, {"message", "The command is empty or too long."}}}});

    auto *process = new QProcess(this);
    auto *timer = new QTimer(process);
    auto *output = new QByteArray;
    auto *timedOut = new bool(false);
    process->setProcessChannelMode(QProcess::MergedChannels);
    connect(process, &QProcess::readyRead, process, [process, output] {
        // Keep reading so the command never blocks on a full pipe, but only
        // hold on to the first part.
        const QByteArray chunk = process->readAll();
        if (output->size() <= MaxOutput)
            output->append(chunk);
    });
    connect(timer, &QTimer::timeout, process, [process, timedOut] {
        *timedOut = true;
        process->kill();
    });
    const auto finish = [process, output, timedOut, reply](int exitCode) {
        const bool truncated = output->size() > MaxOutput;
        const QJsonObject result{{"ok", true},
                                 {"exit_code", *timedOut ? -1 : exitCode},
                                 {"output", QString::fromUtf8(output->left(MaxOutput))},
                                 {"truncated", truncated},
                                 {"timed_out", *timedOut}};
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
    timer->start(qBound(1, timeoutSeconds, 120) * 1000);
    process->start(m_bwrap, arguments(m_directory, command));
}
