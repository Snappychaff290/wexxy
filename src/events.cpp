#include "events.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

constexpr int RecentKept = 50;
constexpr int SeenKept = 400;

bool nameOk(const QString &name) {
    static const QRegularExpression pattern("^[a-z0-9][a-z0-9._-]{0,63}$");
    return pattern.match(name).hasMatch();
}

quint64 inodeOf(const QString &path) {
    struct stat info {};
    if (::stat(QFile::encodeName(path).constData(), &info) != 0)
        return 0;
    return quint64(info.st_ino);
}

// Holds the bus's lock file for as long as it lives, as `snappy-event` does
// with flock(1), so a post and a trim never interleave.
class Lock {
public:
    explicit Lock(const QString &path) {
        m_fd = ::open(QFile::encodeName(path + ".lock").constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (m_fd >= 0 && ::flock(m_fd, LOCK_EX) != 0) {
            ::close(m_fd);
            m_fd = -1;
        }
    }
    ~Lock() {
        if (m_fd >= 0)
            ::close(m_fd);
    }
    bool held() const { return m_fd >= 0; }

private:
    int m_fd = -1;
};

}

EventBus::EventBus(QObject *parent) : QObject(parent) {
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, &EventBus::readNew);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, &EventBus::readNew);
    m_poll.setInterval(3000);
    connect(&m_poll, &QTimer::timeout, this, &EventBus::readNew);
}

QString EventBus::defaultPath() {
    const QString set = qEnvironmentVariable("SNAPPY_EVENTS");
    if (!set.isEmpty())
        return set;
    QString state = qEnvironmentVariable("XDG_STATE_HOME");
    if (state.isEmpty())
        state = QDir::homePath() + "/.local/state";
    return state + "/omarchy/snappy.events.jsonl";
}

bool EventBus::parse(const QByteArray &line, QJsonObject *event) {
    if (line.size() > MaxLine)
        return false;
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(line, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return false;
    const QJsonObject raw = document.object();
    const QString source = raw.value("source").toString();
    const QString kind = raw.value("kind").toString();
    const QString id = raw.value("id").toString();
    if (!nameOk(source) || !nameOk(kind) || id.isEmpty() || id.size() > 64 || !raw.value("t").isDouble())
        return false;
    QString level = raw.value("level").toString("info");
    if (level != "notice" && level != "alert")
        level = "info";
    QJsonObject clean{{"id", id},
                      {"t", raw.value("t").toDouble()},
                      {"source", source},
                      {"kind", kind},
                      {"level", level},
                      {"text", raw.value("text").toString().simplified().left(300)}};
    const QString say = raw.value("say").toString().simplified().left(160);
    if (!say.isEmpty())
        clean["say"] = say;
    const QString mood = raw.value("mood").toString();
    if (!mood.isEmpty() && mood.size() <= 16)
        clean["mood"] = mood;
    if (raw.value("data").isObject())
        clean["data"] = raw.value("data").toObject();
    *event = clean;
    return true;
}

void EventBus::start(const QString &path) {
    m_path = path;
    m_recent.clear();
    m_seen.clear();
    m_partial.clear();
    m_lastTime = 0;
    m_offset = 0;
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (file.open(QIODevice::ReadOnly)) {
        const QByteArray all = file.readAll();
        const qsizetype end = all.lastIndexOf('\n') + 1;
        for (const QByteArray &line : all.left(end).split('\n')) {
            QJsonObject event;
            if (parse(line, &event))
                keep(event);
        }
        m_offset = end;
    }
    m_inode = inodeOf(path);
    watch();
    m_poll.start();
}

void EventBus::watch() {
    const QString directory = QFileInfo(m_path).absolutePath();
    if (!m_watcher.directories().contains(directory))
        m_watcher.addPath(directory);
    // A file replaced by a rename drops out of the watcher; put it back.
    if (QFile::exists(m_path) && !m_watcher.files().contains(m_path))
        m_watcher.addPath(m_path);
}

void EventBus::keep(const QJsonObject &event) {
    m_recent << event;
    while (m_recent.size() > RecentKept)
        m_recent.removeFirst();
    m_seen << event.value("id").toString();
    while (m_seen.size() > SeenKept)
        m_seen.removeFirst();
    m_lastTime = qMax(m_lastTime, qint64(event.value("t").toDouble()));
}

void EventBus::readNew() {
    if (m_path.isEmpty())
        return;
    watch();
    const quint64 inode = inodeOf(m_path);
    if (inode == 0)
        return;
    QFile file(m_path);
    if (!file.open(QIODevice::ReadOnly))
        return;
    // Trimmed (a new file in its place) or cut short: read it from the top,
    // and let what was seen before decide what is new.
    const bool fresh = inode != m_inode || file.size() < m_offset;
    if (fresh) {
        m_inode = inode;
        m_offset = 0;
        m_partial.clear();
    }
    if (file.size() == m_offset)
        return;
    file.seek(m_offset);
    QByteArray chunk = m_partial + file.readAll();
    m_offset = file.pos();
    const qsizetype end = chunk.lastIndexOf('\n') + 1;
    // A line still being written waits for its newline.
    m_partial = chunk.mid(end);
    if (m_partial.size() > MaxLine)
        m_partial.clear();
    for (const QByteArray &line : chunk.left(end).split('\n')) {
        QJsonObject event;
        if (!parse(line, &event))
            continue;
        if (m_seen.contains(event.value("id").toString()))
            continue;
        if (fresh && qint64(event.value("t").toDouble()) < m_lastTime)
            continue;
        keep(event);
        if (event.value("source").toString() != "wexxy")
            emit received(event);
    }
}

bool EventBus::post(const QString &kind, const QString &text, const QString &level, const QJsonObject &data,
                    QString *error) {
    auto fail = [error](const QString &why) {
        if (error)
            *error = why;
        return false;
    };
    if (m_path.isEmpty())
        return fail("The event bus isn't started.");
    if (!nameOk(kind))
        return fail("An event's kind is lowercase letters, digits, dots, dashes and underscores.");
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QJsonObject event{{"id", QString("%1-%2").arg(now).arg(QRandomGenerator::global()->generate(), 8, 16, QChar('0'))},
                      {"t", double(now)},
                      {"source", "wexxy"},
                      {"kind", kind},
                      {"level", level},
                      {"text", text.simplified().left(300)}};
    if (!data.isEmpty())
        event["data"] = data;
    const QByteArray line = QJsonDocument(event).toJson(QJsonDocument::Compact) + "\n";
    if (line.size() > MaxLine)
        return fail("The event is too big.");

    Lock lock(m_path);
    if (!lock.held())
        return fail("The event bus is locked.");
    QFile file(m_path);
    if (!file.open(QIODevice::Append) || file.write(line) != line.size())
        return fail("Couldn't write to " + m_path);
    file.close();
    if (file.size() > MaxBytes) {
        QFile whole(m_path);
        if (whole.open(QIODevice::ReadOnly)) {
            QList<QByteArray> lines = whole.readAll().split('\n');
            whole.close();
            if (!lines.isEmpty() && lines.last().isEmpty())
                lines.removeLast();
            QSaveFile trimmed(m_path);
            if (trimmed.open(QIODevice::WriteOnly)) {
                for (qsizetype i = qMax<qsizetype>(0, lines.size() - KeepLines); i < lines.size(); ++i)
                    trimmed.write(lines[i] + "\n");
                trimmed.commit();
            }
        }
    }
    return true;
}

QJsonArray EventBus::recent(int count, const QString &kindPrefix) const {
    QList<QJsonObject> picked;
    for (auto it = m_recent.crbegin(); it != m_recent.crend() && picked.size() < count; ++it) {
        const QString kind = it->value("kind").toString();
        if (kindPrefix.isEmpty() || kind == kindPrefix || kind.startsWith(kindPrefix + "."))
            picked.prepend(*it);
    }
    QJsonArray list;
    for (const auto &event : picked)
        list << event;
    return list;
}
