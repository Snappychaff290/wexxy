#pragma once

#include <QObject>
#include <QProcess>
#include <QStringList>

class QAudioSource;
class QIODevice;

// The wake word: keeps the microphone open and feeds it to a small local
// recognizer (wake/wake.py, running Vosk) that only knows the wake phrases.
// Audio never leaves the machine here; it is only once a phrase is heard
// that Wexxy starts a normal recording.
class Wake : public QObject {
    Q_OBJECT

public:
    explicit Wake(QObject *parent = nullptr);
    ~Wake() override;

    // The directory the recognizer and its model are installed in.
    static QString directory();
    static bool installed();
    // The phrases as the recognizer needs them: lower case, with names it
    // doesn't know spelled as words it does ("wexbide" as "wex bide").
    static QStringList spoken(const QStringList &phrases);

    bool listening() const { return m_ready; }
    // Empty when the wake word can run; otherwise what's in the way.
    QString problem() const { return m_problem; }

    void start(const QStringList &phrases);
    void stop();

signals:
    void detected();
    void changed();

private:
    void fail(const QString &problem);

    QProcess m_recognizer;
    QAudioSource *m_source = nullptr;
    QIODevice *m_audio = nullptr;
    QString m_script;
    QString m_problem;
    bool m_ready = false;
    bool m_stopping = false;
};
