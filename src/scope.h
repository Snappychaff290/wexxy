#pragma once

#include <QJsonObject>

// What a signal card draws for a capture. The picture is always worked out
// from the capture's own decoded facts, never from text the model typed.
namespace Scope {

// One infrared press as marks and spaces in microseconds, rebuilt from the
// protocol's standard timing. Empty for a protocol whose timing isn't known
// here.
QJsonObject infraredFrame(const QString &protocol, quint32 address, quint32 command);

// An EM4100 tag's 64-bit frame as the reader sees it: Manchester coded, 64
// carrier cycles (512 µs at 125 kHz) per bit. Empty unless `data` is 5 bytes.
QJsonObject em4100Frame(const QByteArray &data);

// The drawing for a capture's facts, or empty when it has nothing to draw.
// An infrared capture that kept its timings is drawn from those, marked
// "recorded". Pulse trains carry "pulses" ([level, µs] pairs), "segments" (the named
// parts, with "marked" on check bits), "total" and "shortest"; a sub-GHz
// listen carries "bars", one per frequency.
QJsonObject trace(const QJsonObject &facts);

}
