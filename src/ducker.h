#pragma once

#include <QJsonArray>
#include <QList>
#include <QObject>

// Turns other apps' sound down while Wexxy listens, so music or a video
// doesn't drown out what you say, and puts it back afterwards. Only the
// other apps' streams are lowered, through pactl; the speakers' own volume
// and Wexxy's chirps are left alone.
class Ducker : public QObject {
    Q_OBJECT

public:
    struct Stream {
        int index = -1;
        QList<int> volumes;
    };

    // With `enabled` false (the tests) it never touches the machine's sound.
    explicit Ducker(bool enabled = true, QObject *parent = nullptr);
    ~Ducker() override;

    // The streams from `pactl -f json list sink-inputs` that belong to other
    // apps and are playing, with the volume of each channel.
    static QList<Stream> others(const QJsonArray &sinkInputs, qint64 ownPid, const QString &ownName);

    void setDucked(bool ducked);
    bool ducked() const { return m_ducked; }
    // How loud the other apps are kept while listening, 0 to 1.
    void setLevel(double level) { m_level = qBound(0.0, level, 1.0); }

private:
    static void setVolumes(int index, const QList<int> &volumes);

    bool m_enabled;
    bool m_ducked = false;
    double m_level = 0.15;
    QList<Stream> m_lowered;
};
