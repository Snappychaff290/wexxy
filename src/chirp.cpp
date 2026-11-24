#include "chirp.h"

#include <QtEndian>
#include <cmath>

namespace Chirp {

namespace {

// The Flipper's speaker is a piezo disc driven by a plain square wave: one
// timbre, thin and bright, so moods differ only in pitch and pace. The base
// pitches sit in the octaves the Flipper's own sounds use.
struct MoodVoice {
    double baseHz;
    int blipMs;
};

MoodVoice voiceFor(const QString &mood) {
    if (mood == "excited") return {1760, 45};
    if (mood == "teaching") return {1047, 70};
    if (mood == "thinking") return {880, 80};
    if (mood == "confused") return {988, 65};
    if (mood == "worried") return {784, 80};
    if (mood == "proud") return {1175, 55};
    return {1319, 60}; // happy, and anything without a voice of its own
}

bool isVowel(QChar c) {
    return QStringLiteral("aeiouyæøåäöüáéíóúàèìòù").contains(c.toLower());
}

// FNV-1a rather than qHash, which is seeded per process: a word has to keep
// its pitch from one run to the next.
quint32 stableHash(const QString &text) {
    quint32 hash = 2166136261u;
    for (const char byte : text.toLower().toUtf8()) {
        hash ^= static_cast<quint8>(byte);
        hash *= 16777619u;
    }
    return hash;
}

double semitones(double hz, double steps) { return hz * std::pow(2.0, steps / 12.0); }

void appendSilence(QByteArray &pcm, int ms) {
    pcm.append(QByteArray(2 * (SampleRate * ms / 1000), '\0'));
}

void appendBlip(QByteArray &pcm, const Blip &blip, double volume, bool vibrato) {
    const int count = SampleRate * blip.lengthMs / 1000;
    // A piezo starts and stops almost at once; a millisecond or two of ramp
    // is only there so laptop speakers don't click.
    const int attack = SampleRate / 1000, release = SampleRate * 3 / 1000;
    // The disc rings around 2.7 kHz and has no bass at all. A band-pass
    // (RBJ biquad) over the square wave gives that small, nasal beep.
    const double w = 2 * M_PI * 2700.0 / SampleRate, alpha = std::sin(w) / (2 * 0.9);
    const double b0 = alpha, b2 = -alpha, a0 = 1 + alpha, a1 = -2 * std::cos(w), a2 = 1 - alpha;
    double x1 = 0, x2 = 0, y1 = 0, y2 = 0, phase = 0;
    for (int i = 0; i < count; ++i) {
        const double progress = double(i) / count;
        double hz = semitones(blip.hz, blip.bendSemitones * progress);
        if (vibrato) // ±40 cents, the wobble of a confused dolphin
            hz = semitones(hz, 0.4 * std::sin(2 * M_PI * 14 * i / SampleRate));
        phase = std::fmod(phase + hz / SampleRate, 1.0);
        const double x = phase < 0.5 ? 1 : -1;
        const double y = (b0 * x + b2 * x2 - a1 * y1 - a2 * y2) / a0;
        x2 = x1; x1 = x; y2 = y1; y1 = y;
        double envelope = 1;
        if (i < attack) envelope = double(i) / attack;
        else if (count - i < release) envelope = double(count - i) / release;
        // Mostly the ringing, with a little of the raw square for bite.
        const double mixed = qBound(-1.0, 0.85 * y + 0.15 * x, 1.0);
        const qint16 value = qint16(mixed * envelope * volume * 0.5 * 32767);
        char bytes[2];
        qToLittleEndian(value, bytes);
        pcm.append(bytes, 2);
    }
}

}

QStringList moods() {
    return {"idle", "listening", "thinking", "working", "happy", "excited",
            "teaching", "confused", "worried", "proud", "sleepy"};
}

// Each run of vowels plus the consonants after it is a syllable; consonants
// before the first vowel belong to the first one ("string" is one, "hello"
// is "hell" + "o").
QStringList syllables(const QString &word) {
    QStringList result;
    QString current;
    bool seenVowel = false, inConsonants = false;
    for (const QChar c : word) {
        if (!c.isLetterOrNumber())
            continue;
        const bool vowel = isVowel(c);
        if (vowel && seenVowel && inConsonants) {
            result << current;
            current.clear();
        }
        if (vowel) {
            seenVowel = true;
            inConsonants = false;
        } else if (seenVowel) {
            inConsonants = true;
        }
        current += c;
    }
    if (!current.isEmpty())
        result << current;
    return result;
}

Voice render(const QString &line, const QString &mood, double volume) {
    Voice voice;
    const MoodVoice tone = voiceFor(mood);
    const bool thinking = mood == "thinking";
    const bool falling = mood == "confused" || mood == "worried";
    int inSentence = 0, total = 0;

    const auto now = [&] { return int(voice.pcm.size() / 2 * 1000LL / SampleRate); };
    const auto add = [&](const QString &syllable, double steps, double bend, int reveal) {
        Blip blip;
        blip.startMs = now();
        blip.lengthMs = tone.blipMs;
        blip.hz = semitones(tone.baseHz, steps);
        blip.bendSemitones = bend;
        blip.revealChars = reveal;
        blip.syllable = syllable;
        appendBlip(voice.pcm, blip, volume, mood == "confused");
        voice.blips << blip;
    };

    int position = 0;
    while (position < line.size() && total < MaxSyllables) {
        // One word: letters and digits, then whatever punctuation trails it.
        int start = position;
        while (start < line.size() && !line[start].isLetterOrNumber())
            ++start;
        int end = start;
        while (end < line.size() && (line[end].isLetterOrNumber() || line[end] == '\''))
            ++end;
        int after = end;
        while (after < line.size() && !line[after].isLetterOrNumber() && !line[after].isSpace())
            ++after;
        if (start == end)
            break;
        const QString word = line.mid(start, end - start), punctuation = line.mid(end, after - end);
        const bool question = punctuation.contains('?');
        const QStringList parts = syllables(word);

        int consumed = 0;
        for (int i = 0; i < parts.size() && total < MaxSyllables; ++i, ++total, ++inSentence) {
            double steps = int(stableHash(parts[i]) % 7) - 3; // ±3 semitones
            if (mood == "happy" && i == 0) steps += 1;        // the stressed syllable
            if (mood == "excited") steps += 0.5 * inSentence; // rising through the sentence
            if (falling) steps -= 0.5 * inSentence;
            consumed += parts[i].size();
            const bool last = i == parts.size() - 1;
            add(parts[i], steps, last && question ? 4 : 0, last ? after : start + consumed);
            appendSilence(voice.pcm, 25);
            if (thinking)
                break;
        }
        if (thinking)
            break;

        if (punctuation.contains(',') || punctuation.contains(';') || punctuation.contains(':')) {
            appendSilence(voice.pcm, 120);
        } else if (punctuation.contains('.') || punctuation.contains('!') || question) {
            appendSilence(voice.pcm, 250);
            inSentence = 0;
        } else {
            appendSilence(voice.pcm, 45);
        }
        position = after;
    }

    if (mood == "proud" && !voice.blips.isEmpty())
        for (const double steps : {0.0, 4.0, 7.0}) { // a little major arpeggio to finish
            add({}, steps, 0, line.size());
            appendSilence(voice.pcm, 15);
        }

    // Whatever was cut by the syllable cap still gets shown with the last blip.
    if (!voice.blips.isEmpty())
        voice.blips.last().revealChars = line.size();
    voice.durationMs = now();
    return voice;
}

}
