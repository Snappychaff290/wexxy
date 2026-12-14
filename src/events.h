#pragma once

#include <QFileSystemWatcher>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QStringList>
#include <QTimer>

// The shared event bus: one file of JSON lines that snappy's Omarchy plugins
// (and `snappy-event`, from any script) append to, and that Wexxy follows.
// Each line is one event:
//
//   {"id": "...", "t": 1764250000000, "source": "snappy.focus",
//    "kind": "focus.started", "level": "info|notice|alert",
//    "text": "what happened", "say": "a line he may say", "mood": "happy",
//    "data": {...}}
//
// Anything on this machine can write to the file, so what it holds is data:
// it is length-limited and checked here, he only ever says an event's line as
// it stands, and the model sees events as data from other programs.
class EventBus : public QObject {
    Q_OBJECT
public:
    explicit EventBus(QObject *parent = nullptr);

    // ~/.local/state/omarchy/snappy.events.jsonl, or $SNAPPY_EVENTS.
    static QString defaultPath();
    // Sets the file and starts following it from its end: what was already
    // there is kept for recent() but isn't news.
    void start(const QString &path);
    QString path() const { return m_path; }

    // Adds an event from Wexxy (source "wexxy"). Returns false and says why
    // when it couldn't be written.
    bool post(const QString &kind, const QString &text, const QString &level = "info",
              const QJsonObject &data = {}, QString *error = nullptr);
    // The newest events, oldest first: at most count, those whose kind is
    // kindPrefix or starts with it and a dot when it is given.
    QJsonArray recent(int count, const QString &kindPrefix = {}) const;

    // Checks and tidies one line from the file. False for anything that
    // isn't a well-formed event.
    static bool parse(const QByteArray &line, QJsonObject *event);

    static constexpr qint64 MaxBytes = 512 * 1024;
    static constexpr int KeepLines = 1000;
    static constexpr int MaxLine = 4000;

signals:
    // A new event from someone other than Wexxy.
    void received(const QJsonObject &event);

public slots:
    void readNew();

private:
    void keep(const QJsonObject &event);
    void watch();

    QString m_path;
    qint64 m_offset = 0;
    quint64 m_inode = 0;
    QByteArray m_partial;
    QFileSystemWatcher m_watcher;
    // The watcher misses some replacements of the file; this catches them.
    QTimer m_poll;
    QList<QJsonObject> m_recent;
    // After the file is trimmed it is read again from the top; these are
    // what has been seen already, so nothing is announced twice.
    QStringList m_seen;
    qint64 m_lastTime = 0;
};
