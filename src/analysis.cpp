#include "analysis.h"

#include <QJsonArray>
#include <QHash>
#include <QRegularExpression>
#include <algorithm>

namespace Analysis {

namespace {

QJsonObject field(const QString &name, int first, int last) {
    return {{"name", name}, {"bytes", QJsonArray{first, last}}};
}

QJsonArray group(const QString &label, const QString &bits) { return {label, bits}; }

}

QString em4100Frame(const QByteArray &data) {
    if (data.size() != 5)
        return {};
    QString frame(9, '1');
    int columns[4] = {0, 0, 0, 0};
    for (int nibble = 0; nibble < 10; ++nibble) {
        const quint8 byte = quint8(data[nibble / 2]);
        const int value = nibble % 2 == 0 ? byte >> 4 : byte & 0x0F;
        int parity = 0;
        for (int bit = 3; bit >= 0; --bit) {
            const int on = (value >> bit) & 1;
            frame += on ? '1' : '0';
            parity ^= on;
            columns[3 - bit] ^= on;
        }
        frame += parity ? '1' : '0';
    }
    for (const int column : columns)
        frame += column ? '1' : '0';
    return frame + '0';
}

bool em4100Decode(const QString &frame, QByteArray *data) {
    if (frame.size() != 64 || !frame.startsWith(QString(9, '1')) || frame[63] != '0')
        return false;
    QByteArray bytes(5, '\0');
    int columns[4] = {0, 0, 0, 0};
    for (int nibble = 0; nibble < 10; ++nibble) {
        int value = 0, parity = 0;
        for (int bit = 0; bit < 4; ++bit) {
            const int on = frame[9 + nibble * 5 + bit] == '1';
            value = (value << 1) | on;
            parity ^= on;
            columns[bit] ^= on;
        }
        if (parity != (frame[9 + nibble * 5 + 4] == '1'))
            return false;
        bytes[nibble / 2] = char(quint8(bytes[nibble / 2]) | (nibble % 2 == 0 ? value << 4 : value));
    }
    for (int column = 0; column < 4; ++column)
        if (columns[column] != (frame[59 + column] == '1'))
            return false;
    if (data)
        *data = bytes;
    return true;
}

QJsonObject lfrfid(const QString &protocol, const QByteArray &data) {
    QJsonObject facts{{"kind", "rfid"},
                      {"protocol", protocol},
                      {"frequency_khz", 125},
                      {"raw_hex", QString::fromLatin1(data.toHex().toUpper())}};

    if (protocol.compare("EM4100", Qt::CaseInsensitive) == 0 && data.size() == 5) {
        quint32 id = 0;
        for (int i = 1; i < 5; ++i)
            id = (id << 8) | quint8(data[i]);
        const QString frame = em4100Frame(data);
        facts["decoded"] = QJsonObject{
            {"customer_id", QString::fromLatin1(data.left(1).toHex().toUpper())},
            {"card_id", double(id)},
            {"card_id_hex", QString::fromLatin1(data.mid(1).toHex().toUpper())},
            // The facility/card split printed on many EM4100 fobs: the third
            // byte, then the last two as one number.
            {"facility_code", quint8(data[2])},
            {"card_number", (quint8(data[3]) << 8) | quint8(data[4])},
        };
        facts["fields"] = QJsonArray{field("version / customer", 0, 0), field("card ID", 1, 4)};

        QJsonArray groups{group("header", frame.left(9))};
        for (int nibble = 0; nibble < 10; ++nibble) {
            const QString row = frame.mid(9 + nibble * 5, 5);
            groups << group(QString("%1 nibble %2").arg(nibble < 2 ? "customer" : "card ID").arg(nibble + 1),
                            row.left(4) + " p" + row.right(1));
        }
        groups << group("column parity", frame.mid(59, 4)) << group("stop", frame.right(1));
        facts["bit_groups"] = groups;
        facts["summary"] = QString("EM4100 tag, card ID %1").arg(id);
    } else {
        facts["fields"] = QJsonArray{field("data", 0, int(qMax(qsizetype(0), data.size() - 1)))};
        facts["summary"] = QString("%1 tag, %2").arg(protocol, QString::fromLatin1(data.toHex().toUpper()));
    }
    return facts;
}

QJsonObject infrared(const QString &protocol, quint32 address, quint32 command) {
    return {
        {"kind", "ir"},
        {"protocol", protocol},
        {"decoded", QJsonObject{{"address", QString("0x%1").arg(address, 2, 16, QChar('0')).toUpper().replace("0X", "0x")},
                                {"command", QString("0x%1").arg(command, 2, 16, QChar('0')).toUpper().replace("0X", "0x")}}},
        {"summary", QString("%1 remote press, address 0x%2, command 0x%3")
                        .arg(protocol)
                        .arg(address, 2, 16, QChar('0'))
                        .arg(command, 2, 16, QChar('0'))},
    };
}

QJsonObject parseRfidRead(const QString &output) {
    // A read prints the protocol name and the tag's data as hex on one line
    // ("EM4100 1A00C0FFEE"); the lines around it are progress chatter.
    static const QRegularExpression line(R"(^\s*([A-Za-z][\w\-/ ]*?)[:\s]+((?:[0-9A-Fa-f]{2}\s?){2,})\s*$)",
                                         QRegularExpression::MultilineOption);
    auto matches = line.globalMatch(output);
    while (matches.hasNext()) {
        const auto match = matches.next();
        const QByteArray data = QByteArray::fromHex(match.captured(2).remove(' ').toLatin1());
        if (!data.isEmpty())
            return lfrfid(match.captured(1).trimmed(), data);
    }
    return {};
}

QJsonObject parseIrReceive(const QString &output) {
    static const QRegularExpression line(R"(([A-Za-z][\w]*),\s*A:\s*0x([0-9A-Fa-f]+),\s*C:\s*0x([0-9A-Fa-f]+))");
    const auto match = line.match(output);
    if (!match.hasMatch())
        return {};
    return infrared(match.captured(1), match.captured(2).toUInt(nullptr, 16), match.captured(3).toUInt(nullptr, 16));
}

QJsonArray parseStorageList(const QString &output) {
    static const QRegularExpression line(R"(^\s*\[([FD])\]\s+(.+?)(?:\s+(\d+)b)?\s*$)", QRegularExpression::MultilineOption);
    QJsonArray entries;
    auto matches = line.globalMatch(output);
    while (matches.hasNext()) {
        const auto match = matches.next();
        QJsonObject entry{{"name", match.captured(2)}, {"type", match.captured(1) == "D" ? "dir" : "file"}};
        if (match.captured(1) == "F")
            entry["size"] = match.captured(3).toInt();
        entries << entry;
    }
    return entries;
}

QByteArray parseStorageRead(const QString &output) {
    static const QRegularExpression header(R"(Size: (\d+)\r?\n)");
    const auto match = header.match(output);
    if (!match.hasMatch())
        return {};
    const QByteArray rest = output.mid(match.capturedEnd()).toUtf8();
    const QByteArray content = rest.left(match.captured(1).toInt());
    return content.isNull() ? QByteArray("") : content;
}

QJsonArray parseIrFile(const QByteArray &content) {
    QJsonArray signalList;
    QJsonObject current;
    const auto flush = [&] {
        if (current.contains("name") && current.contains("type"))
            signalList << current;
        current = {};
    };
    // Saved numbers are four bytes, lowest first: "04 00 00 00" is 0x4.
    const auto number = [](const QString &bytes) {
        quint32 value = 0;
        const QStringList parts = bytes.split(' ', Qt::SkipEmptyParts);
        for (int i = qMin(parts.size(), 4) - 1; i >= 0; --i)
            value = value << 8 | (parts[i].toUInt(nullptr, 16) & 0xFF);
        return QString::number(value, 16).toUpper();
    };
    for (const QString &raw : QString::fromUtf8(content).split('\n')) {
        const QString line = raw.trimmed();
        const int colon = line.indexOf(':');
        if (line.startsWith('#') || colon < 0)
            continue;
        const QString key = line.left(colon).trimmed(), value = line.mid(colon + 1).trimmed();
        if (key == "name") {
            flush();
            current["name"] = value;
        } else if (key == "type" || key == "protocol") {
            current[key] = value;
        } else if (key == "address" || key == "command") {
            current[key] = number(value);
        } else if (key == "frequency") {
            current[key] = value.toInt();
        } else if (key == "duty_cycle") {
            current[key] = qRound(value.toDouble() * 100);
        } else if (key == "data") {
            current["samples"] = value.simplified();
        }
    }
    flush();
    return signalList;
}

QString irTxArguments(const QJsonObject &signal) {
    static const QRegularExpression word("^[A-Za-z0-9_]{1,31}$");
    static const QRegularExpression hex("^(?:0[xX])?([0-9A-Fa-f]{1,8})$");
    static const QRegularExpression samples("^[0-9]+( [0-9]+){0,1023}$");
    if (signal.value("type").toString() == "raw") {
        const int frequency = signal.value("frequency").toInt(), duty = signal.value("duty_cycle").toInt();
        const QString data = signal.value("samples").toString();
        if (frequency < 10000 || frequency > 56000 || duty < 1 || duty > 100 || !samples.match(data).hasMatch())
            return {};
        return QString("RAW F:%1 DC:%2 %3").arg(frequency).arg(duty).arg(data);
    }
    const QString protocol = signal.value("protocol").toString();
    const auto address = hex.match(signal.value("address").toString().trimmed());
    const auto command = hex.match(signal.value("command").toString().trimmed());
    if (!word.match(protocol).hasMatch() || protocol.compare("RAW", Qt::CaseInsensitive) == 0
        || !address.hasMatch() || !command.hasMatch())
        return {};
    return QString("%1 %2 %3").arg(protocol, address.captured(1).toUpper(), command.captured(1).toUpper());
}

QString commandBody(const QString &output) {
    static const QRegularExpression colour("\x1b\\[[0-9;]*m");
    QString body = QString(output).remove(colour);
    const int echo = body.indexOf('\n');
    body = echo < 0 ? QString() : body.mid(echo + 1);
    body = body.trimmed();
    if (body.endsWith(">:"))
        body.chop(2);
    return body.trimmed();
}

QJsonArray parseLoaderList(const QString &output) {
    QJsonArray names;
    for (const QString &raw : commandBody(output).split('\n')) {
        const QString line = raw.trimmed();
        if (!line.isEmpty() && !line.endsWith(':'))
            names << line;
    }
    return names;
}

QJsonArray parseAppTree(const QString &output) {
    QJsonArray apps;
    for (const auto &value : parseStorageList(output)) {
        const QString path = value.toObject().value("name").toString();
        if (value.toObject().value("type").toString() != "file" || !path.endsWith(".fap") || !appNameAllowed(path))
            continue;
        apps << QJsonObject{{"name", path.section('/', -1).chopped(4)},
                            {"category", path.section('/', -2, -2)},
                            {"path", path}};
    }
    return apps;
}

bool appNameAllowed(const QString &app) {
    // No quotes or control characters: the name is typed onto a command line.
    static const QRegularExpression name(R"(^[A-Za-z0-9][A-Za-z0-9 ._()\[\]+&\-]{0,63}$)");
    static const QRegularExpression path(R"(^/ext/apps(/[A-Za-z0-9 ._()\[\]+&\-]+)+\.fap$)");
    if (app.startsWith('/'))
        return app.size() <= 200 && !app.contains("..") && path.match(app).hasMatch();
    return name.match(app).hasMatch();
}

bool storagePathAllowed(const QString &path) {
    static const QRegularExpression plain(R"(^/ext(/[A-Za-z0-9 ._()+\-]+)*$)");
    if (path.size() > 200 || !plain.match(path).hasMatch() || path.contains(".."))
        return false;
    for (const QString &secret : {"/ext/u2f", "/ext/apps_data/totp", "/ext/.int", "/ext/.config"})
        if (path.compare(secret, Qt::CaseInsensitive) == 0 || path.startsWith(secret + "/", Qt::CaseInsensitive))
            return false;
    return true;
}

QString nfcDumpError(const QString &dumpOutput) {
    static const QRegularExpression colour("\x1b\\[[0-9;]*m");
    static const QRegularExpression error(R"(Error:\s*([^\r\n]*))");
    return error.match(QString(dumpOutput).remove(colour)).captured(1).trimmed();
}

QJsonObject parseNfcActivation(const QString &output) {
    static const QRegularExpression colour("\x1b\\[[0-9;]*m");
    static const QRegularExpression line(R"(UID:\s*((?:[0-9A-Fa-f]{2}\s+)+)ATQA:\s*([0-9A-Fa-f]{4})\s+SAK:\s*([0-9A-Fa-f]{2}))");
    const auto match = line.match(QString(output).remove(colour));
    if (!match.hasMatch())
        return {};
    return {{"uid", match.captured(1).simplified().toUpper()},
            {"atqa", match.captured(2).toUpper()},
            {"sak", match.captured(3).toUpper()}};
}

QByteArray parseNfcRx(const QString &output) {
    static const QRegularExpression colour("\x1b\\[[0-9;]*m");
    static const QRegularExpression rx(R"(Rx:\s*((?:[0-9A-Fa-f]{2}\s*)+))");
    return QByteArray::fromHex(rx.match(QString(output).remove(colour)).captured(1).remove(QRegularExpression("\\s")).toLatin1());
}

QJsonObject parseNfcProbe(const QString &family, const QString &output) {
    const QByteArray rx = parseNfcRx(output);
    QByteArray uid;
    if (family == "15" && rx.size() >= 10 && rx[0] == 0) {
        // Flags, DSFID, then the UID least significant byte first.
        uid = rx.mid(2, 8);
        std::reverse(uid.begin(), uid.end());
    } else if (family == "14b" && rx.size() >= 12 && quint8(rx[0]) == 0x50) {
        uid = rx.mid(1, 4); // the PUPI
    } else if (family == "felica") {
        // Length byte (when the reader passes it on), 0x01, then the IDm.
        const int at = rx.size() >= 10 && rx[0] == 1 ? 1 : rx.size() >= 11 && rx[1] == 1 ? 2 : -1;
        if (at > 0)
            uid = rx.mid(at, 8);
    }
    if (uid.isEmpty())
        return {};
    return {{"uid", QString::fromLatin1(uid.toHex(' ').toUpper())}, {"family", family}};
}

QJsonObject parseSubghzListen(const QString &output) {
    QString body = commandBody(output);
    static const QRegularExpression listening(R"(Listening at frequency:\s*(\d+)[^\r\n]*)");
    static const QRegularExpression packets(R"(Packets received\s+(\d+))");
    const auto started = listening.match(body);
    if (!started.hasMatch())
        return {{"error", body.section('\n', -1).trimmed().left(200)}};
    QString heard = body.mid(started.capturedEnd());
    const auto count = packets.match(heard);
    if (count.hasMatch())
        heard = heard.left(count.capturedStart());
    heard = heard.trimmed();
    return {{"tuned_hz", started.captured(1).toDouble()},
            {"packets", count.captured(1).toInt()},
            {"heard", heard.left(3000)},
            {"heard_truncated", heard.size() > 3000}};
}

QString rfidEmulateArguments(const QByteArray &file) {
    const QString text = QString::fromUtf8(file.left(4096));
    if (!text.contains("Flipper RFID key"))
        return {};
    static const QRegularExpression type(R"(^Key type:\s*([A-Za-z0-9_\-]+)\s*$)", QRegularExpression::MultilineOption);
    static const QRegularExpression data(R"(^Data:\s*((?:[0-9A-Fa-f]{2}\s*)+)$)", QRegularExpression::MultilineOption);
    const QString key = type.match(text).captured(1);
    const QString bytes = data.match(text).captured(1).remove(QRegularExpression("\\s")).toUpper();
    return key.isEmpty() || bytes.isEmpty() ? QString() : key + " " + bytes;
}

QString nfcDumpProtocol(int sak) {
    if (sak == 0x00)
        return "mfu"; // Ultralight and NTAG
    if (sak & 0x08)
        return "mfc"; // Classic, including the ones that also speak ISO 14443-4
    if (sak & 0x20)
        return "14_4a"; // DESFire, bank cards, passports: the ISO 14443-4 layer only
    return {};
}

QJsonObject nfcRead(const QJsonObject &card, const QByteArray &file) {
    const QString text = QString::fromUtf8(file).contains("Flipper NFC device") ? QString::fromUtf8(file) : QString();
    const auto value = [&text](const QString &key) {
        const QRegularExpression line("^" + QRegularExpression::escape(key) + R"(:\s*(.+?)\s*$)",
                                      QRegularExpression::MultilineOption);
        return line.match(text).captured(1);
    };
    const QByteArray uid = QByteArray::fromHex(card.value("uid").toString().remove(' ').toLatin1());
    if (uid.isEmpty())
        return {};
    const int sak = card.value("sak").toString().toInt(nullptr, 16);
    const QString radio = card.value("family").toString();
    // What the SAK byte says the card is, before anything has been read.
    const QString family = radio == "15" ? "ISO 15693 tag (ICODE, SLIX or similar)"
                         : radio == "14b" ? "ISO 14443-B card"
                         : radio == "felica" ? "FeliCa card"
                         : sak == 0x00 ? "Mifare Ultralight or NTAG"
                         : sak == 0x09 ? "Mifare Classic Mini"
                         : sak == 0x08 ? "Mifare Classic 1K"
                         : sak == 0x18 ? "Mifare Classic 4K"
                         : (sak & 0x08) ? "Mifare Classic with ISO 14443-4"
                         : (sak & 0x20) ? "ISO 14443-4 card (DESFire, a bank card, or similar)"
                         : "ISO 14443-3A card";
    const QString type = value("Device type");
    QJsonObject facts{{"kind", "nfc"},
                      {"protocol", !type.isEmpty() ? type : radio == "15" ? QString("ISO15693-3")
                                   : radio == "14b" ? QString("ISO14443-3B") : radio == "felica" ? QString("FeliCa")
                                   : QString("ISO14443-3A")},
                      {"frequency_mhz", 13.56},
                      {"uid", card.value("uid").toString()},
                      {"uid_bytes", int(uid.size())},
                      {"looks_like", family},
                      // Byte cards draw the UID, which is what identifies the card.
                      {"raw_hex", QString::fromLatin1(uid.toHex().toUpper())},
                      {"fields", QJsonArray{field("UID", 0, int(uid.size() - 1))}}};
    for (const QString key : {"atqa", "sak", "family"})
        if (card.contains(key))
            facts[key] = card.value(key);
    for (const QString key : {"ATS", "Application data", "Protocol info"})
        if (!value(key).isEmpty())
            facts[key.toLower().replace(' ', '_')] = value(key);

    if (!text.isEmpty()) {
        // The saved file is the whole read: pages, blocks, and whatever else
        // this kind of card gave up. Long ones are cut, and marked as cut.
        const int limit = 6000;
        facts["file"] = text.left(limit);
        facts["file_truncated"] = text.size() > limit;
    }
    facts["summary"] = QString("%1, UID %2").arg(type.isEmpty() ? family : type + " card", facts.value("uid").toString());
    return facts;
}

QJsonObject describeFile(const QString &name, const QByteArray &content) {
    const QString text = QString::fromUtf8(content.left(4096));
    QJsonObject facts{{"kind", "file"}, {"name", name}, {"size", int(content.size())}};
    static const QRegularExpression filetype(R"(^Filetype:\s*(.+?)\s*$)", QRegularExpression::MultilineOption);
    const QString type = filetype.match(text).captured(1);
    facts["protocol"] = type.isEmpty() ? QString("unknown") : type;
    // The first few "key: value" lines say most of what a saved capture is.
    static const QRegularExpression pair(R"(^([A-Za-z_][\w ]*):\s*(.+?)\s*$)", QRegularExpression::MultilineOption);
    QJsonObject header;
    auto matches = pair.globalMatch(text);
    while (matches.hasNext() && header.size() < 12) {
        const auto match = matches.next();
        header[match.captured(1)] = match.captured(2).left(120);
    }
    facts["header"] = header;
    // A BadUSB script is plain keystroke commands with no header; the whole
    // script (up to a point) goes along so it can be explained line by line.
    static const QRegularExpression ducky(R"(^(REM|DELAY|STRING|STRINGLN|GUI|CTRL|ALT|ENTER|DEFAULT_DELAY|ID)\b)",
                                          QRegularExpression::MultilineOption);
    if (type.isEmpty() && name.endsWith(".txt", Qt::CaseInsensitive) && ducky.match(text).hasMatch()) {
        const QString script = QString::fromUtf8(content);
        facts["protocol"] = "BadUSB script";
        facts["script"] = script.left(8000);
        facts["script_truncated"] = script.size() > 8000;
        facts["summary"] = QString("%1 (BadUSB script), %2 lines").arg(name).arg(script.count('\n') + 1);
        return facts;
    }
    facts["summary"] = QString("%1 (%2), %3 bytes").arg(name, type.isEmpty() ? QString("unknown type") : type).arg(content.size());
    return facts;
}

QJsonArray parseWifiScan(const QString &output) {
    static const QRegularExpression line(
        R"(RSSI:\s*(-?\d+)\s+Ch:\s*(\d+)\s+BSSID:\s*((?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2})\s+ESSID:\s?([^\r\n]*))");
    QHash<QString, QJsonObject> strongest;
    auto matches = line.globalMatch(output);
    while (matches.hasNext()) {
        const auto match = matches.next();
        const QString bssid = match.captured(3).toLower();
        const int rssi = match.captured(1).toInt(), channel = match.captured(2).toInt();
        if (strongest.contains(bssid) && strongest[bssid].value("rssi").toInt() >= rssi)
            continue;
        strongest[bssid] = QJsonObject{
            {"ssid", match.captured(4).trimmed().left(64)},
            {"bssid", bssid},
            {"channel", channel},
            // 2.4 GHz channels sit 5 MHz apart from 2412; channel 14 is the odd one.
            {"frequency_mhz", channel == 14 ? 2484 : channel >= 1 && channel <= 13 ? 2407 + 5 * channel : 0},
            {"rssi", rssi}};
    }
    // A name carried by more than one BSSID is the shape of an evil twin:
    // a second access point impersonating a network to lure its clients.
    // Flagged so you can spot one standing up against your own SSID; benign
    // mesh and extender setups look the same, so it is a hint, not a verdict.
    QHash<QString, int> byName;
    for (const auto &network : strongest)
        if (!network.value("ssid").toString().isEmpty())
            byName[network.value("ssid").toString()]++;

    QList<QJsonObject> sorted = strongest.values();
    std::sort(sorted.begin(), sorted.end(), [](const QJsonObject &a, const QJsonObject &b) {
        return a.value("rssi").toInt() > b.value("rssi").toInt();
    });
    QJsonArray networks;
    for (auto network : sorted) {
        if (byName.value(network.value("ssid").toString()) > 1)
            network["duplicate_ssid"] = true;
        networks << network;
    }
    return networks;
}

QJsonObject parseDeauthWatch(const QString &output) {
    // Everything the board printed between the start banner and the script's
    // own end marker. Its prompts and chatter carry no MAC address; a sniffed
    // deauth frame is printed with the addresses it names.
    static const QRegularExpression address("(?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}");
    const QString body = output.section("Stop with stopscan", 1).section("WEXXY_DONE", 0, 0);

    QJsonArray frames;
    QHash<QString, int> byBssid;
    for (const QString &line : body.split(QRegularExpression("[\\r\\n]+"), Qt::SkipEmptyParts)) {
        auto macs = address.globalMatch(line);
        if (!macs.hasNext())
            continue;
        if (frames.size() < 50)
            frames << line.trimmed().left(160);
        // Tally every address the frame names. A deauth storm against one
        // network repeats that network's BSSID, so the most-named addresses
        // point at which network is being knocked off the air.
        while (macs.hasNext())
            byBssid[macs.next().captured(0).toLower()]++;
    }

    QList<QPair<QString, int>> ranked;
    for (auto it = byBssid.begin(); it != byBssid.end(); ++it)
        if (it.value() > 0 && it.key() != "ff:ff:ff:ff:ff:ff")
            ranked << qMakePair(it.key(), it.value());
    std::sort(ranked.begin(), ranked.end(), [](const auto &a, const auto &b) { return a.second > b.second; });

    QJsonArray targets;
    for (const auto &entry : ranked) {
        if (targets.size() >= 5)
            break;
        targets << QJsonObject{{"bssid", entry.first}, {"frames", entry.second}};
    }
    return QJsonObject{{"deauth_frames_seen", frames.size()}, {"frames", frames}, {"targets", targets}};
}

QJsonObject parseKeyValues(const QString &output) {
    static const QRegularExpression line(R"(^\s*([\w.]+)\s*:\s*(.+?)\s*$)", QRegularExpression::MultilineOption);
    QJsonObject values;
    auto matches = line.globalMatch(output);
    while (matches.hasNext()) {
        const auto match = matches.next();
        values[match.captured(1)] = match.captured(2);
    }
    return values;
}

}
