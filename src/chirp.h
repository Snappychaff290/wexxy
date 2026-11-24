#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

// The dolphin's voice: one piezo blip per syllable, like the Flipper's own
// speaker, and no speech synthesis.
// Everything here is a pure function of the line and the mood, so the same
// word always sounds the same and the tests can check buffers directly.
namespace Chirp {

constexpr int SampleRate = 22050;
constexpr int MaxSyllables = 40;

struct Blip {
    int startMs = 0;
    int lengthMs = 0;
    double hz = 0;
    double bendSemitones = 0; // a question's last syllable glides up
    int revealChars = 0;      // how much of the line is typed once this blip sounds
    QString syllable;
};

struct Voice {
    QByteArray pcm; // signed 16-bit mono at SampleRate
    QVector<Blip> blips;
    int durationMs = 0;
};

QStringList moods();
QStringList syllables(const QString &word);
Voice render(const QString &line, const QString &mood, double volume = 0.6);

}
