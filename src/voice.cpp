#include "voice.h"

#include <QAudioFormat>
#include <QAudioSink>
#include <QAudioSource>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMediaDevices>
#include <QStandardPaths>
#include <QtEndian>
#include <algorithm>
#include <cmath>

namespace {

constexpr int RecordRate = 16000;
constexpr int MinClipMs = 300;

QJsonObject runJson(const QString &program, const QStringList &arguments) {
    QProcess process;
    process.start(program, arguments);
    if (!process.waitForFinished(5000))
        return {};
    return QJsonDocument::fromJson(process.readAllStandardOutput()).object();
}

}

Voice::Voice(QObject *parent) : QObject(parent) {
    m_superwhisper = QStandardPaths::findExecutable("superwhisper");
    m_ticker.setInterval(15);
    connect(&m_ticker, &QTimer::timeout, this, &Voice::tick);
    m_endpointer.setInterval(100);
    connect(&m_endpointer, &QTimer::timeout, this, [this] {
        // Measure each new tenth of a second of the clip.
        const QByteArray &pcm = m_capture.data();
        const qsizetype window = RecordRate * 2 / 10;
        while (pcm.size() - m_measured >= window) {
            double sum = 0;
            for (qsizetype i = m_measured; i < m_measured + window; i += 2) {
                const double value = qFromLittleEndian<qint16>(pcm.constData() + i);
                sum += value * value;
            }
            m_levels << std::sqrt(sum / (window / 2));
            m_measured += window;
        }
        if (qEnvironmentVariableIsSet("WEXXY_DEBUG") && !m_levels.isEmpty())
            qInfo("level %d: %.0f", int(m_levels.size()), m_levels.last());
        const int verdict = endpoint(m_levels);
        if (verdict != 0) {
            m_endpointer.stop();
            emit handsFreeEnded(verdict > 0);
        }
    });
    m_poll.setInterval(200);
    connect(&m_poll, &QTimer::timeout, this, &Voice::pollTranscript);
}

Voice::~Voice() {
    if (!m_clipPath.isEmpty())
        QFile::remove(m_clipPath);
}

QString Voice::listenProblem() const {
    if (m_superwhisper.isEmpty())
        return tr("Voice needs Superwhisper to turn speech into text, and it isn't installed. Typing still works.");
    if (QMediaDevices::defaultAudioInput().isNull())
        return tr("No microphone found. Typing still works.");
    return {};
}

void Voice::speak(const QString &line, const QString &mood, double volume, bool silent) {
    stopSpeaking();
    m_voice = Chirp::render(line, mood, volume);
    m_lineLength = line.size();
    m_nextBlip = 0;
    m_speaking = true;
    m_clock.start();
    m_ticker.start();

    // Muted, or with nowhere to play, the bubble still types at the pace
    // the chirps would have set.
    if (silent || m_voice.pcm.isEmpty() || QMediaDevices::defaultAudioOutput().isNull())
        return;
    QAudioFormat format;
    format.setSampleRate(Chirp::SampleRate);
    format.setChannelCount(1);
    format.setSampleFormat(QAudioFormat::Int16);
    m_pcm = m_voice.pcm;
    m_playback.setBuffer(&m_pcm);
    m_playback.open(QIODevice::ReadOnly);
    m_sink = new QAudioSink(QMediaDevices::defaultAudioOutput(), format, this);
    m_sink->start(&m_playback);
}

void Voice::tick() {
    const qint64 now = m_clock.elapsed();
    int reveal = -1;
    while (m_nextBlip < m_voice.blips.size() && m_voice.blips[m_nextBlip].startMs <= now) {
        const Chirp::Blip &next = m_voice.blips[m_nextBlip++];
        reveal = next.revealChars;
        // A single tone can't glide, so a bend is heard as its end pitch.
        emit blip(next.hz * std::pow(2.0, next.bendSemitones / 12.0), next.lengthMs);
    }
    if (reveal >= 0)
        emit revealed(reveal);
    if (now >= m_voice.durationMs) {
        // Wait for the last blip to leave the speaker before closing it.
        if (m_sink && now < m_voice.durationMs + 120)
            return;
        stopSpeaking();
        emit revealed(m_lineLength);
        emit speakingFinished();
    }
}

void Voice::stopSpeaking() {
    m_ticker.stop();
    m_speaking = false;
    if (m_sink) {
        m_sink->stop();
        m_sink->deleteLater();
        m_sink = nullptr;
    }
    m_playback.close();
}

int Voice::endpoint(const QList<double> &levels) {
    // The first moments are the microphone opening, not the room.
    constexpr int Skip = 3;
    if (levels.size() < Skip + 5)
        return 0;
    // The room is the quietest third of a second in the clip; rooms differ a
    // lot, so speech is judged against that, and it has to hold for two
    // tenths of a second so a click or a bump doesn't count.
    double room = -1;
    for (int i = Skip + 2; i < levels.size(); ++i) {
        const double average = (levels[i] + levels[i - 1] + levels[i - 2]) / 3;
        room = room < 0 ? average : qMin(room, average);
    }
    const double threshold = qMax(350.0, room * 2.5);
    int lastSpeech = -1;
    for (int i = Skip + 1; i < levels.size(); ++i)
        if (levels[i] > threshold && levels[i - 1] > threshold)
            lastSpeech = i;
    if (lastSpeech < 0)
        return levels.size() >= 50 ? -1 : 0;        // five seconds of nothing
    // A breath or a search for the next word can run past a second, so the
    // quiet has to last clearly longer than that before the clip is sent.
    if (levels.size() - 1 - lastSpeech >= 18)
        return 1;                                   // 1.8 s of quiet after speech
    return levels.size() >= 300 ? 1 : 0;            // thirty seconds is plenty
}

bool Voice::startRecording(QString *error, bool handsFree) {
    if (m_source)
        return true;
    const QString problem = listenProblem();
    if (!problem.isEmpty()) {
        *error = problem;
        return false;
    }
    cancelListening();
    QAudioFormat format;
    format.setSampleRate(RecordRate);
    format.setChannelCount(1);
    format.setSampleFormat(QAudioFormat::Int16);
    m_capture.close();
    m_capture.setData(QByteArray());
    m_capture.open(QIODevice::WriteOnly);
    m_source = new QAudioSource(QMediaDevices::defaultAudioInput(), format, this);
    m_source->start(&m_capture);
    if (m_source->error() != QAudio::NoError) {
        delete m_source;
        m_source = nullptr;
        *error = tr("Can't record from the microphone.");
        return false;
    }
    m_levels.clear();
    m_measured = 0;
    if (handsFree)
        m_endpointer.start();
    emit recordingChanged();
    return true;
}

QByteArray Voice::wav(const QByteArray &pcm, int sampleRate) {
    QByteArray header(44, '\0');
    const auto put32 = [&header](int offset, quint32 value) { qToLittleEndian(value, header.data() + offset); };
    const auto put16 = [&header](int offset, quint16 value) { qToLittleEndian(value, header.data() + offset); };
    memcpy(header.data(), "RIFF", 4);
    put32(4, quint32(36 + pcm.size()));
    memcpy(header.data() + 8, "WAVEfmt ", 8);
    put32(16, 16);
    put16(20, 1); // PCM
    put16(22, 1); // mono
    put32(24, quint32(sampleRate));
    put32(28, quint32(sampleRate * 2));
    put16(32, 2);
    put16(34, 16);
    memcpy(header.data() + 36, "data", 4);
    put32(40, quint32(pcm.size()));
    return header + pcm;
}

void Voice::stopRecording() {
    if (!m_source)
        return;
    m_endpointer.stop();
    m_source->stop();
    m_source->deleteLater();
    m_source = nullptr;
    m_capture.close();
    const QByteArray pcm = m_capture.data();
    emit recordingChanged();

    // A tap rather than a hold: nothing was said.
    if (pcm.size() < RecordRate * 2 * MinClipMs / 1000)
        return failListening({});

    m_clipPath = QDir(QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)).filePath("wexxy-clip.wav");
    QFile clip(m_clipPath);
    if (!clip.open(QIODevice::WriteOnly) || clip.write(wav(pcm, RecordRate)) < 0)
        return failListening(tr("Can't save the recording."));
    clip.close();

    // Superwhisper transcribes in the background and reports the result
    // under the session id it hands back.
    const QJsonObject started = runJson(m_superwhisper, {"transcribe", m_clipPath});
    if (!started.value("ok").toBool())
        return failListening(tr("Superwhisper couldn't start transcribing. Run `superwhisper doctor` to see why."));
    m_session = started.value("session_id").toInt(-1);
    m_transcribing = true;
    m_waiting.start();
    m_poll.start();
    emit recordingChanged();
}

void Voice::pollTranscript() {
    const QJsonObject last = runJson(m_superwhisper, {"read"});
    if (last.value("session_id").toInt(-2) == m_session) {
        const QString text = last.value("text").toString().trimmed();
        m_poll.stop();
        m_transcribing = false;
        QFile::remove(m_clipPath);
        emit recordingChanged();
        if (text.isEmpty())
            emit listenFailed(tr("I didn't catch any words."));
        else
            emit transcribed(text);
        return;
    }
    if (m_waiting.elapsed() > 30000)
        failListening(tr("Superwhisper took too long to transcribe."));
}

void Voice::failListening(const QString &message) {
    m_poll.stop();
    m_transcribing = false;
    emit recordingChanged();
    if (!message.isEmpty())
        emit listenFailed(message);
}

void Voice::cancelListening() {
    m_endpointer.stop();
    if (m_source) {
        m_source->stop();
        m_source->deleteLater();
        m_source = nullptr;
        m_capture.close();
    }
    m_poll.stop();
    m_transcribing = false;
    emit recordingChanged();
}
