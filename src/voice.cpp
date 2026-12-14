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

// The first moments of a clip are the microphone opening, not the room.
constexpr int Skip = 3;
// Tenths of a second of quiet after speech before a hands-free clip is sent.
constexpr int QuietToSend = 18;

// The last tenth of a second that was speech, or -1 if none was. The room is
// the quietest third of a second in the clip; rooms differ a lot, so speech
// is judged against that, and it has to hold for two tenths of a second so
// a click or a bump doesn't count.
int lastSpeech(const QList<double> &levels) {
    double room = -1;
    for (int i = Skip + 2; i < levels.size(); ++i) {
        const double average = (levels[i] + levels[i - 1] + levels[i - 2]) / 3;
        room = room < 0 ? average : qMin(room, average);
    }
    const double threshold = qMax(350.0, room * 2.5);
    int last = -1;
    for (int i = Skip + 1; i < levels.size(); ++i)
        if (levels[i] > threshold && levels[i - 1] > threshold)
            last = i;
    return last;
}

double rms(const char *samples, qsizetype bytes) {
    double sum = 0;
    for (qsizetype i = 0; i + 1 < bytes; i += 2) {
        const double value = qFromLittleEndian<qint16>(samples + i);
        sum += value * value;
    }
    return std::sqrt(sum / qMax(qsizetype(1), bytes / 2));
}

// A low-pass at 350 Hz (RBJ biquad, used twice over). The chirps are a
// square wave pushed through a band-pass near 2.7 kHz, with nothing below
// about 600 Hz; a voice has most of its weight down here.
struct LowPass {
    double b0, b1, b2, a1, a2;
};

LowPass lowPass(int sampleRate) {
    const double w = 2 * M_PI * 350.0 / sampleRate, alpha = std::sin(w) / (2 * 0.7071), c = std::cos(w);
    const double a0 = 1 + alpha;
    return {(1 - c) / 2 / a0, (1 - c) / a0, (1 - c) / 2 / a0, -2 * c / a0, (1 - alpha) / a0};
}

// The loudness of what is left under the low-pass; `memory` (four values)
// carries the filter from one stretch of samples to the next.
double lowRms(const char *samples, qsizetype bytes, const LowPass &k, double *memory) {
    double sum = 0;
    for (qsizetype i = 0; i + 1 < bytes; i += 2) {
        double value = qFromLittleEndian<qint16>(samples + i);
        for (double *z = memory; z < memory + 4; z += 2) {
            const double out = k.b0 * value + z[0];
            z[0] = k.b1 * value - k.a1 * out + z[1];
            z[1] = k.b2 * value - k.a2 * out;
            value = out;
        }
        sum += value * value;
    }
    return std::sqrt(sum / qMax(qsizetype(1), bytes / 2));
}

}

Voice::Voice(QObject *parent) : QObject(parent) {
    m_superwhisper = QStandardPaths::findExecutable("superwhisper");
    m_ticker.setInterval(15);
    connect(&m_ticker, &QTimer::timeout, this, &Voice::tick);
    m_endpointer.setInterval(50);
    connect(&m_endpointer, &QTimer::timeout, this, &Voice::measure);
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
    // Nobody can speak over a dolphin that has stopped.
    stopWatching();
}

int Voice::endpoint(const QList<double> &levels, int patience) {
    if (levels.size() < Skip + 5)
        return 0;
    const int last = lastSpeech(levels);
    if (last < 0)
        return levels.size() >= patience ? -1 : 0;  // five seconds of nothing, by default
    // A breath or a search for the next word can run past a second, so the
    // quiet has to last clearly longer than that before the clip is sent.
    if (levels.size() - 1 - last >= QuietToSend)
        return 1;                                   // 1.8 s of quiet after speech
    return levels.size() >= 300 ? 1 : 0;            // thirty seconds is plenty
}

double Voice::sendingIn(const QList<double> &levels) {
    if (levels.size() < Skip + 5)
        return -1;
    const int last = lastSpeech(levels);
    const int quiet = int(levels.size()) - 1 - last;
    // The gaps between words are quiet too; the countdown only shows once
    // the quiet has outlasted them.
    if (last < 0 || quiet < 4)
        return -1;
    return qBound(0.0, 1.0 - double(quiet) / QuietToSend, 1.0);
}

double Voice::meterValue(double rms) {
    // 40 dB is a quiet room on most microphones, 76 dB a raised voice.
    return qBound(0.0, (20 * std::log10(qMax(1.0, rms)) - 40) / 36, 1.0);
}

QList<double> Voice::lowBandLevels(const QByteArray &pcm, int sampleRate) {
    QList<double> levels;
    const LowPass filter = lowPass(sampleRate);
    double memory[4] = {0, 0, 0, 0};
    const qsizetype window = qsizetype(sampleRate) * 2 / 10;
    for (qsizetype at = 0; at + window <= pcm.size(); at += window)
        levels << lowRms(pcm.constData() + at, window, filter, memory);
    return levels;
}

bool Voice::spokenOver(const QList<double> &low) {
    constexpr int Hold = 3;
    if (low.size() < Skip + Hold)
        return false;
    // The room is judged from before the last three tenths, so a voice that
    // starts at once isn't taken for the room.
    double room = 0;
    bool known = false;
    for (int i = Skip + 2; i < low.size() - Hold; ++i) {
        const double average = (low[i] + low[i - 1] + low[i - 2]) / 3;
        room = known ? qMin(room, average) : average;
        known = true;
    }
    const double threshold = qMax(200.0, room * 3);
    for (int i = int(low.size()) - Hold; i < low.size(); ++i)
        if (low[i] <= threshold)
            return false;
    return true;
}

void Voice::measure() {
    const QByteArray &pcm = m_capture.data();
    // Twenty times a second for the picture of the clip.
    const qsizetype step = RecordRate * 2 / 20;
    bool drawn = false;
    while (pcm.size() - m_metered >= step) {
        if (!m_watching) {
            m_meter << meterValue(rms(pcm.constData() + m_metered, step));
            drawn = true;
        }
        m_metered += step;
    }
    while (m_meter.size() > 32)
        m_meter.removeFirst();
    // And each new tenth of a second for deciding when it is over.
    const qsizetype window = RecordRate * 2 / 10;
    static const LowPass filter = lowPass(RecordRate);
    while (pcm.size() - m_measured >= window) {
        m_levels << rms(pcm.constData() + m_measured, window);
        if (m_watching)
            m_low << lowRms(pcm.constData() + m_measured, window, filter, m_filter);
        m_measured += window;
        if (qEnvironmentVariableIsSet("WEXXY_DEBUG"))
            qInfo("level %d: %.0f%s", int(m_levels.size()), m_levels.last(),
                  m_watching ? qPrintable(QString(" (under the chirps: %1)").arg(m_low.last(), 0, 'f', 0)) : "");
    }

    if (m_watching) {
        if (!spokenOver(m_low))
            return;
        // Someone is talking over him. The clip starts a little before
        // now, so their first words are in it.
        m_watching = false;
        m_handsFree = true;
        m_patience = 50;
        m_clipStart = qMax(qsizetype(0), m_measured - window * 8);
        m_levels = m_levels.mid(qMax(qsizetype(0), m_levels.size() - 8));
        m_low.clear();
        emit recordingChanged();
        emit bargedIn();
        return;
    }

    const double sendIn = m_handsFree ? sendingIn(m_levels) : -1;
    if (drawn || sendIn != m_sendIn) {
        m_sendIn = sendIn;
        emit meterChanged();
    }
    if (!m_handsFree)
        return;
    const int verdict = endpoint(m_levels, m_patience);
    if (verdict != 0) {
        m_endpointer.stop();
        emit handsFreeEnded(verdict > 0);
    }
}

void Voice::watchForSpeech() {
    if (m_source || m_transcribing || !listenProblem().isEmpty())
        return;
    QString error;
    open(&error, false, 50, true);
}

void Voice::stopWatching() {
    if (!m_watching)
        return;
    closeMicrophone();
    emit recordingChanged();
}

// Lets go of the microphone and forgets the clip's measurements.
void Voice::closeMicrophone() {
    m_endpointer.stop();
    m_watching = false;
    m_handsFree = false;
    if (m_source) {
        m_source->stop();
        m_source->deleteLater();
        m_source = nullptr;
        m_capture.close();
    }
    if (!m_meter.isEmpty() || m_sendIn >= 0) {
        m_meter.clear();
        m_sendIn = -1;
        emit meterChanged();
    }
}

bool Voice::startRecording(QString *error, bool handsFree, int patience) {
    if (m_source && !m_watching)
        return true;
    return open(error, handsFree, patience, false);
}

bool Voice::open(QString *error, bool handsFree, int patience, bool watching) {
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
    m_low.clear();
    std::fill(std::begin(m_filter), std::end(m_filter), 0.0);
    m_measured = m_metered = m_clipStart = 0;
    m_handsFree = handsFree;
    m_patience = patience;
    m_watching = watching;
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
    if (!m_source || m_watching)
        return;
    const qsizetype clipStart = m_clipStart;
    closeMicrophone();
    const QByteArray pcm = m_capture.data().mid(clipStart);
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
    closeMicrophone();
    m_poll.stop();
    m_transcribing = false;
    emit recordingChanged();
}
