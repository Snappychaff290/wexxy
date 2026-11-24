#include "wake.h"

#include <QAudioFormat>
#include <QAudioSource>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMediaDevices>
#include <QStandardPaths>

Wake::Wake(QObject *parent) : QObject(parent) {
    connect(&m_recognizer, &QProcess::readyReadStandardOutput, this, [this] {
        while (m_recognizer.canReadLine()) {
            const QString line = QString::fromUtf8(m_recognizer.readLine()).trimmed();
            if (line == "READY") {
                m_ready = true;
                emit changed();
            } else if (line == "WAKE") {
                emit detected();
            } else if (line.startsWith("ERROR ")) {
                fail(tr("The wake word can't use these words: %1").arg(line.mid(6)));
            }
        }
    });
    connect(&m_recognizer, &QProcess::finished, this, [this] {
        if (!m_stopping && m_problem.isEmpty())
            fail(tr("The wake word listener stopped unexpectedly."));
    });
    connect(&m_recognizer, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            fail(tr("The wake word listener couldn't start. Run `wexxy wake setup` again."));
    });
}

Wake::~Wake() {
    stop();
}

QString Wake::directory() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/wexxy/wake";
}

bool Wake::installed() {
    return QFileInfo(directory() + "/venv/bin/python").isExecutable() && QFileInfo(directory() + "/model").isDir();
}

QStringList Wake::spoken(const QStringList &phrases) {
    QStringList result;
    for (QString phrase : phrases) {
        phrase = phrase.toLower().simplified();
        // The dolphin's name isn't a dictionary word; these two are, and
        // together they sound the same.
        phrase.replace("wexbide", "wex bide");
        if (!phrase.isEmpty())
            result << phrase;
    }
    result.removeDuplicates();
    return result;
}

void Wake::fail(const QString &problem) {
    stop();
    m_problem = problem;
    emit changed();
}

void Wake::start(const QStringList &phrases) {
    stop();
    m_problem.clear();
    if (!installed())
        return fail(tr("The wake word isn't set up yet. Run `wexxy wake setup` in a terminal."));
    if (QMediaDevices::defaultAudioInput().isNull())
        return fail(tr("No microphone found for the wake word."));

    // The recognizer script travels inside the binary; Python needs it as a file.
    m_script = directory() + "/wake.py";
    QFile bundled(":/wake/wake.py"), script(m_script);
    if (!bundled.open(QIODevice::ReadOnly) || !script.open(QIODevice::WriteOnly | QIODevice::Truncate)
        || script.write(bundled.readAll()) < 0)
        return fail(tr("Can't write the wake word listener to %1.").arg(m_script));
    script.close();

    m_stopping = false;
    m_recognizer.start(directory() + "/venv/bin/python",
                       QStringList{m_script, directory() + "/model"} + spoken(phrases));

    QAudioFormat format;
    format.setSampleRate(16000);
    format.setChannelCount(1);
    format.setSampleFormat(QAudioFormat::Int16);
    m_source = new QAudioSource(QMediaDevices::defaultAudioInput(), format, this);
    m_audio = m_source->start();
    if (!m_audio)
        return fail(tr("Can't open the microphone for the wake word."));
    connect(m_audio, &QIODevice::readyRead, this, [this] {
        const QByteArray audio = m_audio->readAll();
        if (m_recognizer.state() == QProcess::Running)
            m_recognizer.write(audio);
    });
    emit changed();
}

void Wake::stop() {
    m_stopping = true;
    m_ready = false;
    if (m_source) {
        m_source->stop();
        m_source->deleteLater();
        m_source = nullptr;
        m_audio = nullptr;
    }
    if (m_recognizer.state() != QProcess::NotRunning) {
        m_recognizer.closeWriteChannel();
        if (!m_recognizer.waitForFinished(500))
            m_recognizer.kill();
        m_recognizer.waitForFinished(500);
    }
    emit changed();
}
