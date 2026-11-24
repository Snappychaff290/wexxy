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
    bool recording() const { return m_source != nullptr; }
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
    bool startRecording(QString *error, bool handsFree = false);
    // What ends a hands-free clip, given the loudness (RMS) of each tenth of
    // a second so far: 0 to keep going, 1 to send it, -1 if nobody spoke.
    static int endpoint(const QList<double> &levels);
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
    void transcribed(const QString &text);
    void listenFailed(const QString &message);

private:
    void tick();
    void pollTranscript();
    void failListening(const QString &message);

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
};
