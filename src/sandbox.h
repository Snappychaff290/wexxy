#pragma once

#include <QJsonObject>
#include <QObject>
#include <functional>

// A small walled-off place where the dolphin can run commands: to decode a
// capture with a script, do sums, or look inside a file. Each command runs
// under bubblewrap with a read-only system, one scratch folder, and nothing
// else: no home directory, no network, none of Wexxy's environment (so no
// API key), and no view of other processes. Time and output are capped.
class Sandbox : public QObject {
    Q_OBJECT

public:
    using Reply = std::function<void(const QJsonObject &)>;

    static constexpr int MaxOutput = 16 * 1024;

    // `directory` is the scratch folder commands see as /work. It is emptied
    // when the sandbox is created, so nothing carries over between runs of
    // the app.
    explicit Sandbox(const QString &directory = {}, QObject *parent = nullptr);

    // Empty when commands can run; otherwise what's missing.
    QString problem() const { return m_problem; }
    QString directory() const { return m_directory; }

    // Puts a file in the scratch folder. Returns the path commands see it
    // at (/work/<name>), or an empty string if it couldn't be written.
    QString place(const QString &name, const QByteArray &content);

    // {"ok", "exit_code", "output", "truncated", "timed_out"}.
    void run(const QString &command, int timeoutSeconds, Reply reply);

    // The bubblewrap arguments for a command; a pure function so the walls
    // can be checked without running anything.
    static QStringList arguments(const QString &workDirectory, const QString &command);

private:
    QString m_directory;
    QString m_bwrap;
    QString m_problem;
};
