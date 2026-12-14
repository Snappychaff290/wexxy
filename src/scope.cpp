#include "scope.h"

#include <QJsonArray>
#include <functional>

#include "analysis.h"

namespace Scope {

namespace {

// Collects a pulse train: runs at the same level are joined, and the parts
// of the frame are named by where they start and end.
struct Train {
    QJsonArray pulses, segments;
    double total = 0, shortest = 0, run = 0;
    int level = -1;

    void pulse(int next, double us) {
        if (next != level && level >= 0) {
            pulses << QJsonArray{level, run};
            run = 0;
        }
        level = next;
        run += us;
        total += us;
        shortest = shortest == 0 ? us : qMin(shortest, us);
    }
    void segment(const QString &label, double from, bool marked = false) {
        segments << QJsonObject{{"label", label}, {"from", from}, {"to", total}, {"marked", marked}};
    }
    QJsonObject finish(const QString &what) {
        if (level >= 0)
            pulses << QJsonArray{level, run};
        return {{"kind", "pulses"}, {"what", what}, {"pulses", pulses}, {"segments", segments},
                {"total", total}, {"shortest", shortest}};
    }
};

// Pulse distance coding (NEC, Samsung): every bit is the same mark, and the
// space after it says whether it was a 0 or a 1. Low bit first.
void distanceBits(Train &train, quint32 value, int bits, double mark, double zero, double one) {
    for (int bit = 0; bit < bits; ++bit) {
        train.pulse(1, mark);
        train.pulse(0, (value >> bit) & 1 ? one : zero);
    }
}

}

QJsonObject infraredFrame(const QString &protocol, quint32 address, quint32 command) {
    const QString name = protocol.toLower();
    Train train;
    const auto part = [&train](const QString &label, bool marked, const std::function<void()> &send) {
        const double from = train.total;
        send();
        train.segment(label, from, marked);
    };

    if (name == "nec" || name == "necext") {
        part("header", false, [&] { train.pulse(1, 9000); train.pulse(0, 4500); });
        const auto byte = [&](const QString &label, quint32 value, bool marked) {
            part(label, marked, [&] { distanceBits(train, value, 8, 560, 560, 1690); });
        };
        if (name == "nec") {
            byte("address", address & 0xFF, false);
            byte("address inverted", ~address & 0xFF, true);
            byte("command", command & 0xFF, false);
            byte("command inverted", ~command & 0xFF, true);
        } else {
            byte("address low", address & 0xFF, false);
            byte("address high", (address >> 8) & 0xFF, false);
            byte("command low", command & 0xFF, false);
            byte("command high", (command >> 8) & 0xFF, false);
        }
        part("stop", false, [&] { train.pulse(1, 560); });
    } else if (name == "samsung32") {
        part("header", false, [&] { train.pulse(1, 4500); train.pulse(0, 4500); });
        const auto byte = [&](const QString &label, quint32 value, bool marked) {
            part(label, marked, [&] { distanceBits(train, value, 8, 550, 550, 1650); });
        };
        byte("address", address & 0xFF, false);
        byte("address again", address & 0xFF, true);
        byte("command", command & 0xFF, false);
        byte("command inverted", ~command & 0xFF, true);
        part("stop", false, [&] { train.pulse(1, 550); });
    } else if (name == "sirc" || name == "sirc15" || name == "sirc20") {
        // Pulse width coding: the mark is long for a 1 and short for a 0.
        const auto bits = [&](quint32 value, int count) {
            for (int bit = 0; bit < count; ++bit) {
                train.pulse(1, (value >> bit) & 1 ? 1200 : 600);
                train.pulse(0, 600);
            }
        };
        part("header", false, [&] { train.pulse(1, 2400); train.pulse(0, 600); });
        part("command", false, [&] { bits(command, 7); });
        part("address", false, [&] { bits(address, name == "sirc" ? 5 : name == "sirc15" ? 8 : 13); });
    } else {
        return {};
    }
    QJsonObject frame = train.finish("ir");
    frame["carrier_khz"] = name.startsWith("sirc") ? 40 : 38;
    return frame;
}

QJsonObject em4100Frame(const QByteArray &data) {
    const QString frame = Analysis::em4100Frame(data);
    if (frame.isEmpty())
        return {};
    constexpr double Half = 256; // half a bit: 32 cycles of the 125 kHz carrier
    Train train;
    const auto part = [&](const QString &label, int first, int count, bool marked) {
        const double from = train.total;
        for (int bit = first; bit < first + count; ++bit) {
            const bool one = frame[bit] == '1';
            train.pulse(one ? 1 : 0, Half);
            train.pulse(one ? 0 : 1, Half);
        }
        train.segment(label, from, marked);
    };
    part("header", 0, 9, false);
    const QString hex = QString::fromLatin1(data.toHex().toUpper());
    for (int nibble = 0; nibble < 10; ++nibble) {
        part(hex.mid(nibble, 1), 9 + nibble * 5, 4, false);
        part("p", 9 + nibble * 5 + 4, 1, true);
    }
    part("col p", 59, 4, true);
    part("stop", 63, 1, false);
    return train.finish("rfid");
}

QJsonObject trace(const QJsonObject &facts) {
    const QString kind = facts.value("kind").toString();
    if (kind == "rfid" && facts.value("protocol").toString().compare("EM4100", Qt::CaseInsensitive) == 0)
        return em4100Frame(QByteArray::fromHex(facts.value("raw_hex").toString().toLatin1()));
    if (kind == "ir" && facts.contains("samples")) {
        // Recorded timings: a mark first, then space and mark by turns.
        Train train;
        int level = 1;
        for (const auto &sample : facts.value("samples").toArray()) {
            if (sample.toDouble() > 0)
                train.pulse(level, sample.toDouble());
            level = 1 - level;
        }
        if (train.total <= 0)
            return {};
        QJsonObject recorded = train.finish("ir");
        recorded["recorded"] = true;
        // One long gap would squeeze the rest flat, so the shortest pulse
        // the drawing allows for is never less than a 300th of the whole.
        recorded["shortest"] = qMax(train.shortest, train.total / 300);
        return recorded;
    }
    if (kind == "ir") {
        const QJsonObject decoded = facts.value("decoded").toObject();
        bool addressOk = false, commandOk = false;
        const quint32 address = decoded.value("address").toString().toUInt(&addressOk, 16);
        const quint32 command = decoded.value("command").toString().toUInt(&commandOk, 16);
        return addressOk && commandOk ? infraredFrame(facts.value("protocol").toString(), address, command) : QJsonObject();
    }
    if (kind == "subghz") {
        int most = 0;
        for (const auto &band : facts.value("bands").toArray())
            most = qMax(most, band.toObject().value("packets").toInt());
        QJsonArray bars;
        for (const auto &value : facts.value("bands").toArray()) {
            const QJsonObject band = value.toObject();
            if (!band.contains("frequency_mhz"))
                continue;
            const int packets = band.value("packets").toInt();
            bars << QJsonObject{{"label", QString("%1 MHz").arg(band.value("frequency_mhz").toDouble(), 0, 'f', 2)},
                                {"value", most > 0 ? double(packets) / most : 0.0},
                                {"text", QString::number(packets)}};
        }
        return bars.isEmpty() ? QJsonObject() : QJsonObject{{"kind", "bars"}, {"what", "subghz"}, {"bars", bars}};
    }
    return {};
}

}
