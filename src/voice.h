#pragma once

#include <QBuffer>
#include <QElapsedTimer>
#include <QObject>
#include <QProcess>
#include <QTimer>

#include "chirp.h"

class QAudioSink;
class QAudioSource;

// Sound in and out: plays the chirps while reporting how much of the line
// they have "said" so the bubble types in sync, records push-to-talk clips
// from the default microphone, and hands them to Superwhisper to transcribe.
class Voice : public QObject {
    Q_OBJECT

public:
    explicit Voice(QObject *parent = nullptr);
    ~Voice() override;

    bool speaking() const { return m_speaking; }
    // The microphone open for a clip; not while it only watches for someone
    // speaking over him.
    bool recording() const { return m_source != nullptr && !m_watching; }
    bool watching() const { return m_watching; }
    // A clip that ends by itself, rather than on a key or a click.
    bool handsFree() const { return m_handsFree && recording(); }
    bool transcribing() const { return m_transcribing; }
    // Empty when speech-to-text is available; otherwise what's missing.
    QString listenProblem() const;

    // With `silent` set nothing plays here: the line is still paced and
    // typed, and blip() lets something else (the Flipper) make the sound.
    void speak(const QString &line, const QString &mood, double volume, bool silent);
    void stopSpeaking();

    // With `handsFree` set there is no key to let go of: the clip ends by
    // itself once the speaker has stopped, and handsFreeEnded() says whether
    // anything was said.
    // `patience` is how many tenths of a second of nothing it waits before
    // giving up.
    bool startRecording(QString *error, bool handsFree = false, int patience = 50);
    // What ends a hands-free clip, given the loudness (RMS) of each tenth of
    // a second so far: 0 to keep going, 1 to send it, -1 if nobody spoke.
    static int endpoint(const QList<double> &levels, int patience = 50);
    // Once the speaker has gone quiet, how much of the wait before the clip
    // is sent is left, from 1 down to 0; -1 while they are talking, between
    // words, or haven't started.
    static double sendingIn(const QList<double> &levels);

    // Opens the microphone while he is talking, to hear the user speak over
    // him. The chirps have no bass, so it listens only below them; when a
    // voice holds there the watch becomes a hands-free clip that already
    // has the first words in it, and bargedIn() says so. Stopping his
    // speech ends the watch.
    void watchForSpeech();
    void stopWatching();
    // The loudness under 350 Hz of each tenth of a second of 16-bit mono.
    static QList<double> lowBandLevels(const QByteArray &pcm, int sampleRate);
    // Whether those levels are someone talking: three tenths in a row well
    // above the room.
    static bool spokenOver(const QList<double> &lowLevels);

    // The clip so far for drawing: the newest loudness last, each 0 to 1,
    // twenty a second. Empty when nothing is being recorded.
    QList<double> meter() const { return m_meter; }
    double sendIn() const { return m_sendIn; }
    // Where a loudness (RMS of 16-bit samples) sits between a quiet room
    // and a raised voice, 0 to 1.
    static double meterValue(double rms);
    // Ends the clip and transcribes it. Clips under 300 ms are dropped.
    void stopRecording();
    void cancelListening();

    static QByteArray wav(const QByteArray &pcm, int sampleRate);

signals:
    void revealed(int characters);
    void blip(double hz, int ms);
    void speakingFinished();
    void recordingChanged();
    void handsFreeEnded(bool heardSpeech);
    void bargedIn();
    void meterChanged();
    void transcribed(const QString &text);
    void listenFailed(const QString &message);

private:
    void tick();
    void pollTranscript();
    void failListening(const QString &message);
    void measure();
    void closeMicrophone();
    bool open(QString *error, bool handsFree, int patience, bool watching);

    QAudioSink *m_sink = nullptr;
    QBuffer m_playback;
    QByteArray m_pcm;
    Chirp::Voice m_voice;
    int m_nextBlip = 0;
    int m_lineLength = 0;
    bool m_speaking = false;
    QElapsedTimer m_clock;
    QTimer m_ticker;

    QAudioSource *m_source = nullptr;
    QBuffer m_capture;
    QString m_superwhisper;
    QString m_clipPath;
    bool m_transcribing = false;
    int m_session = -1;
    QTimer m_poll;
    QElapsedTimer m_waiting;
    QTimer m_endpointer;
    QList<double> m_levels;
    qsizetype m_measured = 0;
    bool m_handsFree = false;
    int m_patience = 50;
    // Watching for speech over his own: the low band's levels, the filter's
    // memory, and where the clip starts once someone is heard.
    bool m_watching = false;
    QList<double> m_low;
    double m_filter[4] = {0, 0, 0, 0};
    qsizetype m_clipStart = 0;
    QList<double> m_meter;
    qsizetype m_metered = 0;
    double m_sendIn = -1;
};
