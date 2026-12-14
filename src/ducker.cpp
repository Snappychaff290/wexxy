#include "ducker.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>

Ducker::Ducker(bool enabled, QObject *parent) : QObject(parent), m_enabled(enabled) {}

Ducker::~Ducker() {
    setDucked(false);
}

QList<Ducker::Stream> Ducker::others(const QJsonArray &sinkInputs, qint64 ownPid, const QString &ownName) {
    QList<Stream> streams;
    for (const QJsonValue &value : sinkInputs) {
        const QJsonObject input = value.toObject();
        const QJsonObject properties = input.value("properties").toObject();
        if (input.value("corked").toBool() || input.value("mute").toBool())
            continue;
        if (properties.value("application.process.id").toString() == QString::number(ownPid))
            continue;
        if (!ownName.isEmpty() && (properties.value("application.name").toString().compare(ownName, Qt::CaseInsensitive) == 0 ||
                                   properties.value("application.process.binary").toString() == ownName))
            continue;
        Stream stream;
        stream.index = input.value("index").toInt(-1);
        const QJsonObject channels = input.value("volume").toObject();
        for (auto it = channels.begin(); it != channels.end(); ++it)
            stream.volumes << it.value().toObject().value("value").toInt();
        if (stream.index >= 0 && !stream.volumes.isEmpty())
            streams << stream;
    }
    return streams;
}

void Ducker::setDucked(bool ducked) {
    if (ducked == m_ducked || !m_enabled)
        return;
    m_ducked = ducked;
    if (!ducked) {
        // A stream that has gone away since just fails quietly.
        for (const Stream &stream : std::as_const(m_lowered))
            setVolumes(stream.index, stream.volumes);
        m_lowered.clear();
        return;
    }
    QProcess pactl;
    pactl.start("pactl", {"-f", "json", "list", "sink-inputs"});
    if (!pactl.waitForFinished(1000))
        return;
    const QJsonArray inputs = QJsonDocument::fromJson(pactl.readAllStandardOutput()).array();
    m_lowered = others(inputs, QCoreApplication::applicationPid(), QCoreApplication::applicationName());
    for (const Stream &stream : std::as_const(m_lowered)) {
        QList<int> quiet;
        for (const int volume : stream.volumes)
            quiet << int(volume * m_level);
        setVolumes(stream.index, quiet);
    }
}

void Ducker::setVolumes(int index, const QList<int> &volumes) {
    QStringList arguments{"set-sink-input-volume", QString::number(index)};
    for (const int volume : volumes)
        arguments << QString::number(volume);
    // Waited for, so a restore lands before the next duck reads the volumes.
    QProcess::execute("pactl", arguments);
}
