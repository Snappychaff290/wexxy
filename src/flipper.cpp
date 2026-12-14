#include "flipper.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QRegularExpression>
#include <QSerialPort>
#include <QSerialPortInfo>

#include "analysis.h"

namespace {

const QString Prompt = QStringLiteral(">: ");
const QString NfcDumpPath = QStringLiteral("/ext/apps_data/wexxy/nfc-read.nfc");

QJsonObject tool(const QString &name, const QString &description, const QJsonObject &properties = {},
                 const QString &tier = "read") {
    return {{"name", name},
            {"description", description},
            {"tier", tier},
            {"input_schema", QJsonObject{{"type", "object"}, {"properties", properties}}}};
}

QJsonObject text(const QString &description) { return {{"type", "string"}, {"description", description}}; }

const QStringList Keys{"up", "down", "left", "right", "ok", "back"};

// The app named in what `loader info` printed, or empty when none is running.
QString runningApp(const QString &output) {
    static const QRegularExpression running("Application \"(.+)\" is running");
    return running.match(output).captured(1);
}

QJsonObject timeoutProperty(int fallback) {
    return {{"timeout_s", QJsonObject{{"type", "integer"},
                                      {"description", QString("Seconds to wait, default %1, at most 60").arg(fallback)}}}};
}

}

Flipper::Flipper(bool watch, QObject *parent) : QObject(parent) {
    m_timeout.setSingleShot(true);
    connect(&m_timeout, &QTimer::timeout, this, [this] {
        if (!m_running)
            return;
        if (m_current.listen && !m_interrupting) {
            // Listened for as long as asked: stop it and keep what it heard.
            m_interrupting = true;
            if (m_device)
                m_device->write("\x03");
            m_timeout.start(1500);
            return;
        }
        if (m_current.until && !m_interrupting) {
            // Nothing showed up in time: stop the command, then report it.
            m_interrupting = true;
            m_current.until = [](const QString &) { return false; };
            m_buffer.clear();
            if (m_device)
                m_device->write("\x03");
            m_timeout.start(1500);
            m_current.done = [done = m_current.done](const QString &, const QString &) { done({}, "timeout"); };
            return;
        }
        finish(m_interrupting ? QString() : "timeout");
    });

    // The Flipper prints a banner when the port opens; let it pass before
    // the first command so its output isn't mistaken for a reply.
    m_settle.setSingleShot(true);
    m_settle.setInterval(500);
    connect(&m_settle, &QTimer::timeout, this, [this] {
        m_buffer.clear();
        enqueue({"help", nullptr, 3000, [this](const QString &output, const QString &error) {
            if (!error.isEmpty() && error != "device_gone" && !m_recovering && m_device) {
                // No prompt: the Flipper may still be in an RPC session that
                // the last program to use it never closed. End it and ask again.
                // Text sent into an RPC session leaves its decoder waiting
                // mid-message, so one stop request isn't enough: a run of
                // them either lands one cleanly or trips a decode error, and
                // both end the session. Ctrl+C then clears whatever spilled
                // onto the command line.
                m_recovering = true;
                m_device->write(rpcMessage(1, 19).repeated(48));
                QTimer::singleShot(900, this, [this] {
                    if (!m_device)
                        return;
                    m_device->write("\x03");
                    m_settle.start();
                });
                return;
            }
            if (!error.isEmpty()) {
                m_problem = tr("The Flipper isn't answering. Close qFlipper or any other app using it, then plug it in again.");
                emit changed();
                return;
            }
            // A prompt can arrive that isn't this command's: the tail of the
            // welcome text the Flipper prints when the port opens. A real
            // reply starts with the command echoed back; anything else is
            // let pass and asked again.
            if (!output.trimmed().startsWith("help") && m_helpTries++ < 6) {
                m_settle.start();
                return;
            }
            m_helpTries = 0;
            m_recovering = false;
            // Commands differ between firmware builds, so the tools on offer
            // come from what this Flipper's own help lists.
            static const QRegularExpression colour("\x1b\\[[0-9;]*m");
            static const QRegularExpression word("[a-z_][a-z0-9_]+");
            auto words = word.globalMatch(QString(output).remove(colour));
            while (words.hasNext())
                m_commands << words.next().captured();
            m_ready = true;
            m_problem.clear();
            emit changed();
            refreshStatus();
        }});
    });

    // Once the port has been idle for a moment, hand it to the screen
    // stream. The pause is longer than the rests between chirps, so a
    // sentence doesn't bounce in and out of RPC.
    m_idle.setSingleShot(true);
    m_idle.setInterval(700);
    connect(&m_idle, &QTimer::timeout, this, &Flipper::enterRpc);

    // Leaving RPC: after the stop request the Flipper sends what it had
    // queued, then goes quiet; a bare return then brings the prompt back.
    m_quiet.setSingleShot(true);
    m_quiet.setInterval(90);
    connect(&m_quiet, &QTimer::timeout, this, [this] {
        if (m_mode != LeavingRpc)
            return;
        m_mode = Cli;
        m_rpcBuffer.clear();
        m_queue.prepend({"", nullptr, 1500, nullptr});
        next();
    });

    // A look answers a moment after a fresh frame arrives, so a screen that
    // is still drawing has settled; an animated one doesn't hold it up.
    m_lookSettle.setSingleShot(true);
    m_lookSettle.setInterval(250);
    connect(&m_lookSettle, &QTimer::timeout, this, [this] {
        finishLook({{"ok", true}, {"data", QJsonObject{{"frame_base64", QString::fromLatin1(m_lastFrame.toBase64())}}}});
    });
    m_lookTimeout.setSingleShot(true);
    m_lookTimeout.setInterval(6000);
    connect(&m_lookTimeout, &QTimer::timeout, this, [this] {
        finishLook(failure("timeout", "The Flipper didn't send its screen."));
    });

    m_health.setInterval(60000);
    connect(&m_health, &QTimer::timeout, this, [this] {
        if (connected() && !m_running)
            refreshStatus();
    });
    m_health.start();

    if (watch) {
        // A tty appearing or vanishing changes /dev, so hot-plug is an event
        // rather than a poll.
        m_watcher.addPath("/dev");
        connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, &Flipper::scan);
        // qFlipper starting or quitting changes nothing in /dev, so that is
        // looked for every couple of seconds.
        auto *poll = new QTimer(this);
        connect(poll, &QTimer::timeout, this, &Flipper::scan);
        poll->start(2000);
        QTimer::singleShot(0, this, &Flipper::scan);
    }
}

Flipper::~Flipper() {
    // Leave the Flipper at its command prompt, not in an RPC session the
    // next program would have to untangle.
    if (m_device && (m_mode == Rpc || m_mode == EnteringRpc)) {
        m_device->write(rpcMessage(++m_commandId, 19));
        m_device->waitForBytesWritten(300);
    }
    delete m_device;
}

QJsonObject Flipper::failure(const QString &code, const QString &message) {
    return {{"ok", false}, {"error", QJsonObject{{"code", code}, {"message", message}}}};
}

void Flipper::scan() {
    // Only one program can hold the port. When qFlipper is running it gets
    // the Flipper, and Wexxy picks it back up once qFlipper has quit.
    bool qflipper = false;
    for (const QString &pid : QDir("/proc").entryList({"[0-9]*"}, QDir::Dirs)) {
        QFile comm("/proc/" + pid + "/comm");
        if (comm.open(QIODevice::ReadOnly) && comm.readAll().trimmed() == "qFlipper")
            qflipper = true;
    }
    if (qflipper) {
        if (m_device)
            detach();
        const QString problem = tr("qFlipper is using the Flipper. Quit it and Wexxy takes over.");
        if (problem != m_problem) {
            m_problem = problem;
            emit changed();
        }
        return;
    }

    QString found;
    for (const auto &info : QSerialPortInfo::availablePorts())
        if (info.vendorIdentifier() == 0x0483 && info.productIdentifier() == 0x5740)
            found = info.systemLocation();

    if (m_device && found != m_portName)
        detach();
    if (found.isEmpty()) {
        if (!m_problem.isEmpty()) {
            m_problem.clear();
            emit changed();
        }
        return;
    }
    if (m_device)
        return;

    auto *port = new QSerialPort(found);
    port->setBaudRate(230400);
    if (!port->open(QIODevice::ReadWrite)) {
        const QString problem = tr("Can't open the Flipper at %1: %2").arg(found, port->errorString());
        delete port;
        if (problem != m_problem) {
            m_problem = problem;
            emit changed();
        }
        return;
    }
    port->setDataTerminalReady(true);
    connect(port, &QSerialPort::errorOccurred, this, [this](QSerialPort::SerialPortError error) {
        if (error == QSerialPort::ResourceError)
            QTimer::singleShot(0, this, &Flipper::detach);
    });
    m_portName = found;
    attach(port);
}

void Flipper::attach(QIODevice *device) {
    m_device = device;
    connect(device, &QIODevice::readyRead, this, &Flipper::received);
    m_settle.start();
    emit changed();
}

void Flipper::detach() {
    if (!m_device)
        return;
    m_device->disconnect(this);
    m_device->deleteLater();
    m_device = nullptr;
    m_portName.clear();
    m_ready = false;
    m_commands.clear();
    m_firmware.clear();
    m_battery = -1;
    m_settle.stop();
    m_timeout.stop();
    m_idle.stop();
    m_quiet.stop();
    m_mode = Cli;
    m_toolActive = false;
    m_recovering = false;
    m_rpcBuffer.clear();
    m_bannerAfter.clear();
    m_lastFrame.clear();
    m_frameFresh = false;
    finishLook(failure("device_gone", "The Flipper was unplugged."));

    // Whatever was running or waiting can't finish any more.
    QList<Operation> pending = m_queue;
    m_queue.clear();
    if (m_running)
        pending.prepend(m_current);
    m_running = m_interrupting = false;
    emit changed();
    for (const auto &operation : pending)
        if (operation.done)
            operation.done({}, "device_gone");
}

void Flipper::enqueue(Operation operation) {
    m_queue << operation;
    next();
}

void Flipper::next() {
    if (m_running || !m_device)
        return;
    if (m_queue.isEmpty()) {
        if (m_mode == Cli && m_ready && m_mirror)
            m_idle.start();
        return;
    }
    m_idle.stop();
    if (m_mode != Cli) {
        leaveRpc();
        return;
    }
    m_current = m_queue.takeFirst();
    m_running = true;
    m_interrupting = false;
    m_buffer.clear();
    m_device->write(m_current.command.toUtf8() + "\r");
    m_timeout.start(m_current.timeoutMs);
    emit changed();
}

// A PB.Main message carrying an empty request in the given oneof field,
// framed with its length as the RPC stream expects.
QByteArray Flipper::rpcMessage(quint32 commandId, int field) {
    const auto varint = [](quint32 value) {
        QByteArray bytes;
        do {
            const quint8 byte = value & 0x7F;
            value >>= 7;
            bytes.append(char(value ? byte | 0x80 : byte));
        } while (value);
        return bytes;
    };
    QByteArray message = QByteArray(1, 0x08) + varint(commandId);     // command_id
    message += varint(quint32(field) << 3 | 2) + QByteArray(1, '\0'); // the request, zero bytes long
    return varint(quint32(message.size())) + message;
}

QByteArray Flipper::rpcVirtualDisplay(quint32 commandId, const QByteArray &frame) {
    const auto varint = [](quint32 value) {
        QByteArray bytes;
        do {
            const quint8 byte = value & 0x7F;
            value >>= 7;
            bytes.append(char(value ? byte | 0x80 : byte));
        } while (value);
        return bytes;
    };
    const auto field = [&varint](int number, const QByteArray &payload) {
        return varint(quint32(number) << 3 | 2) + varint(quint32(payload.size())) + payload;
    };
    // Main { command_id, gui_start_virtual_display_request (26) { first_frame (1) { data (1) } } }
    const QByteArray message = QByteArray(1, 0x08) + varint(commandId) + field(26, field(1, field(1, frame)));
    return varint(quint32(message.size())) + message;
}

QByteArray Flipper::bannerFrame(const QString &title, const QString &line) {
    const int width = 128, height = 64;
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(Qt::white);
    {
        QPainter painter(&image);
        painter.setPen(Qt::black);
        painter.drawRoundedRect(1, 1, width - 3, height - 3, 4, 4);
        QFont font("monospace");
        font.setStyleStrategy(QFont::NoAntialias);
        font.setBold(true);
        font.setPixelSize(13);
        painter.setFont(font);
        painter.drawText(QRect(4, 4, width - 8, 18), Qt::AlignCenter, title);
        painter.drawLine(8, 23, width - 9, 23);
        font.setBold(false);
        font.setPixelSize(10);
        painter.setFont(font);
        painter.drawText(QRect(6, 26, width - 12, height - 30), Qt::AlignCenter | Qt::TextWordWrap, line);
    }
    QByteArray frame(width * height / 8, '\0');
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            if (qGray(image.pixel(x, y)) < 128)
                frame[y * (width / 8) + x / 8] = char(quint8(frame[y * (width / 8) + x / 8]) | (1 << (x % 8)));
    return frame;
}

bool Flipper::subghzFrequencyAllowed(qint64 hz) {
    // The bands the Flipper's radio covers. Listening only.
    return (hz >= 300000000 && hz <= 348000000) || (hz >= 387000000 && hz <= 464000000)
        || (hz >= 779000000 && hz <= 928000000);
}

QList<QByteArray> Flipper::takeFrames(QByteArray &buffer) {
    QList<QByteArray> frames;
    // Reads one varint at `at`; false when the buffer ends inside it.
    const auto varint = [](const QByteArray &bytes, qsizetype &at, quint64 &value) {
        value = 0;
        for (int shift = 0; at < bytes.size() && shift < 64; shift += 7) {
            const quint8 byte = quint8(bytes[at++]);
            value |= quint64(byte & 0x7F) << shift;
            if (!(byte & 0x80))
                return true;
        }
        return false;
    };
    // Walks a message's fields and returns the bytes of length-delimited
    // field `wanted`, skipping everything else.
    const auto field = [&varint](const QByteArray &message, int wanted) {
        qsizetype at = 0;
        quint64 tag = 0, value = 0;
        while (at < message.size() && varint(message, at, tag)) {
            const int type = tag & 7;
            if (type == 0) {
                if (!varint(message, at, value)) break;
            } else if (type == 2) {
                if (!varint(message, at, value) || at + qsizetype(value) > message.size()) break;
                if (int(tag >> 3) == wanted)
                    return message.mid(at, value);
                at += value;
            } else if (type == 5) {
                at += 4;
            } else if (type == 1) {
                at += 8;
            } else {
                break;
            }
        }
        return QByteArray();
    };

    while (true) {
        qsizetype at = 0;
        quint64 length = 0;
        if (!varint(buffer, at, length))
            break;
        if (length > 65536) { // not a message boundary; drop what we have
            buffer.clear();
            break;
        }
        if (at + qsizetype(length) > buffer.size())
            break;
        const QByteArray message = buffer.mid(at, length);
        buffer.remove(0, at + length);
        const QByteArray pixels = field(field(message, 22), 1); // gui_screen_frame.data
        if (pixels.size() == 1024)
            frames << pixels;
    }
    return frames;
}

void Flipper::enterRpc() {
    if (!m_device || !m_ready || !m_mirror || m_running || !m_queue.isEmpty() || m_mode != Cli)
        return;
    m_mode = EnteringRpc;
    m_buffer.clear();
    m_device->write("start_rpc_session\r");
}

void Flipper::leaveRpc() {
    if (!m_device || m_mode == LeavingRpc)
        return;
    if (m_mode == EnteringRpc)
        return; // finish switching first; received() comes back here
    m_mode = LeavingRpc;
    m_frameFresh = false;
    m_device->write(rpcMessage(++m_commandId, 19)); // stop_session
    m_quiet.start();
}

void Flipper::setMirror(bool mirror) {
    if (mirror == m_mirror)
        return;
    m_mirror = mirror;
    if (!mirror && m_mode == Rpc)
        leaveRpc();
    else if (mirror)
        next();
}

void Flipper::beep(double hz, int ms) {
    if (!canBeep() || m_toolActive || hz <= 0 || ms <= 0)
        return;
    // A few blips may wait behind one another, but never pile up.
    if (m_queue.size() > 3)
        return;
    enqueue({QString("buzzer freq %1 %2ms").arg(qRound(hz)).arg(ms), nullptr, ms + 1000, nullptr});
}

void Flipper::received() {
    if (!m_device)
        return;
    const QByteArray bytes = m_device->readAll();

    if (m_mode == EnteringRpc) {
        // The CLI echoes the command; everything after that line is RPC.
        m_buffer += QString::fromLatin1(bytes);
        const int end = m_buffer.indexOf('\n');
        if (end < 0)
            return;
        m_mode = Rpc;
        m_rpcBuffer = m_buffer.mid(end + 1).toLatin1();
        m_buffer.clear();
        m_device->write(rpcMessage(++m_commandId, 20)); // gui_start_screen_stream_request
        if (!m_queue.isEmpty()) {
            leaveRpc();
        } else if (!m_bannerAfter.isEmpty()) {
            // What the last capture came to, on the Flipper's own screen
            // for a moment.
            m_device->write(rpcVirtualDisplay(++m_commandId, m_bannerAfter));
            m_bannerAfter.clear();
            QTimer::singleShot(1800, this, [this] {
                if (m_device && m_mode == Rpc)
                    m_device->write(rpcMessage(++m_commandId, 27)); // gui_stop_virtual_display_request
            });
        }
        return;
    }
    if (m_mode == Rpc || m_mode == LeavingRpc) {
        m_rpcBuffer += bytes;
        const QList<QByteArray> frames = takeFrames(m_rpcBuffer);
        if (!frames.isEmpty()) {
            if (m_mode == Rpc) {
                m_lastFrame = frames.last();
                m_frameFresh = true;
                if (m_look && !m_lookSettle.isActive())
                    m_lookSettle.start();
            }
            emit frame(frames.last());
        }
        if (m_mode == LeavingRpc)
            m_quiet.start();
        return;
    }

    m_buffer += QString::fromUtf8(bytes);
    if (!m_running)
        return;
    if (!m_current.payload.isEmpty() && m_buffer.contains("exit by Ctrl+C")) {
        // The command is waiting for text: type it, then end it once the
        // Flipper has echoed it back.
        const QByteArray payload = m_current.payload;
        m_current.payload.clear();
        m_buffer.clear();
        m_current.until = [size = payload.size()](const QString &echo) { return echo.size() >= size; };
        m_device->write(payload);
        return;
    }
    if (m_current.until && !m_interrupting && m_current.until(m_buffer)) {
        // Got what we came for; Ctrl+C ends the command and brings the
        // prompt back.
        m_interrupting = true;
        m_device->write("\x03");
        m_timeout.start(1500);
        return;
    }
    if ((!m_current.until || m_interrupting) && m_buffer.trimmed().endsWith(Prompt.trimmed()))
        finish({});
}

void Flipper::finish(const QString &errorCode) {
    m_timeout.stop();
    const Operation operation = m_current;
    const QString output = m_buffer;
    m_running = m_interrupting = false;
    m_current = {};
    emit changed();
    if (operation.done)
        operation.done(output, errorCode);
    if (operation.pauseMs > 0 && errorCode.isEmpty())
        QTimer::singleShot(operation.pauseMs, this, &Flipper::next);
    else
        next();
}

void Flipper::finishLook(const QJsonObject &result) {
    m_lookSettle.stop();
    m_lookTimeout.stop();
    if (!m_look)
        return;
    const Reply reply = m_look;
    m_look = nullptr;
    m_toolActive = false;
    reply(result);
}

// Sends one signal with `ir tx`, which prints nothing when it worked.
void Flipper::sendInfrared(const QString &arguments, const QJsonObject &sent, Reply reply) {
    enqueue({"ir tx " + arguments, nullptr, 8000, [this, reply, sent](const QString &output, const QString &error) {
        m_toolActive = false;
        if (!error.isEmpty())
            return reply(failure(error, error == "device_gone" ? "The Flipper was unplugged." : "The Flipper didn't answer."));
        const QString said = Analysis::commandBody(output);
        if (!said.isEmpty())
            return reply(failure("bad_args", "The Flipper wouldn't send that: " + said.section('\n', 0, 0).trimmed()));
        reply({{"ok", true}, {"data", QJsonObject{{"sent", sent}}}});
    }});
}

void Flipper::captureLight(bool on) {
    if (m_commands.contains("led"))
        enqueue({QString("led b %1").arg(on ? 255 : 0), nullptr, 2000, nullptr});
}

void Flipper::caughtLight() {
    if (!m_commands.contains("led"))
        return;
    Operation flash{"led g 255", nullptr, 2000, nullptr};
    flash.pauseMs = 500;
    enqueue(flash);
    enqueue({"led g 0", nullptr, 2000, nullptr});
}

// Newer firmware keeps its NFC commands in a shell of their own: `nfc`
// opens it and `exit` comes back out. Inside, `raw -s` selects whatever
// ISO 14443-A card is on the back and prints its UID, ATQA and SAK; that is
// asked again and again until a card answers. Then `dump -p` reads what the
// card holds into a .nfc file, which is read off the SD card and removed.
//
// The shell's `scanner`, and `dump` without -p, are deliberately not used:
// on a card type the firmware has no name for (a bank card) they print a
// null string, and the Flipper crashes.
void Flipper::readNfc(int seconds, Reply reply) {
    m_nfcDumped = false;
    enqueue({"storage mkdir /ext/apps_data/wexxy", nullptr, 3000, nullptr});
    enqueue({"storage remove " + NfcDumpPath, nullptr, 3000, nullptr});
    captureLight(true);
    enqueue({"nfc", nullptr, 3000, [this, reply, seconds](const QString &opened, const QString &error) {
        const auto stop = [this, reply](const QJsonObject &result) {
            captureLight(false);
            m_toolActive = false;
            reply(result);
        };
        if (error == "device_gone")
            return stop(failure(error, "The Flipper was unplugged."));
        if (opened.contains("NFC app is running"))
            return stop(failure("busy", "The NFC app is open on the Flipper. Close it first."));
        // The shell's prompt is "[nfc]", with the name in colour.
        static const QRegularExpression colour("\x1b\\[[0-9;]*m");
        if (!error.isEmpty() || !QString(opened).remove(colour).contains("[nfc]"))
            return stop(failure("not_supported", "This Flipper's firmware has no NFC reading from the command line. "
                                                 "Its NFC app can still read a card: open it and press OK on Read."));
        waitForNfcCard(seconds, QDateTime::currentMSecsSinceEpoch() + seconds * 1000LL, reply);
    }});
}

void Flipper::waitForNfcCard(int seconds, qint64 deadline, Reply reply) {
    // 30 00 with a checksum is "read page 0": harmless to a card that knows
    // it and ignored by one that doesn't. The select before it is the point.
    enqueue({"raw -p 14a -s -c -d 3000", nullptr, 5000,
             [this, reply, seconds, deadline](const QString &output, const QString &error) {
        if (error == "device_gone") {
            m_toolActive = false;
            return reply(failure(error, "The Flipper was unplugged."));
        }
        const QJsonObject card = Analysis::parseNfcActivation(output);
        if (!card.isEmpty())
            return dumpNfcCard(card, reply);
        if (!error.isEmpty()) {
            // Still running: stop it, so `exit` lands at the shell's prompt.
            if (m_device)
                m_device->write("\x03");
            m_queue.prepend({"", nullptr, 2000, nullptr});
            return leaveNfc(failure("timeout", "The Flipper stopped answering while looking for a card."), reply);
        }
        // With no card it says Error: "No card", in quotes. An error without
        // quotes is the shell refusing the command itself.
        static const QRegularExpression refused(R"(Error:\s*([^"\s][^\r\n]*))");
        const auto match = refused.match(Analysis::commandBody(output));
        if (match.hasMatch())
            return leaveNfc(failure("not_supported", "This Flipper's NFC shell wouldn't look for a card: "
                                                         + match.captured(1).trimmed()), reply);
        probeNfcFamilies({"15", "14b", "felica"}, seconds, deadline, reply);
    }});
}

// The other kinds of 13.56 MHz card have no select step in `raw`, so each is
// sent its own "who is there?" and the answer carries the card's ID.
void Flipper::probeNfcFamilies(QStringList families, int seconds, qint64 deadline, Reply reply) {
    if (families.isEmpty()) {
        if (m_cancelRead || QDateTime::currentMSecsSinceEpoch() >= deadline)
            return leaveNfc(failure("timeout", QString("No card seen in %1 s.").arg(seconds)), reply);
        // The tool still holds the Flipper through the short rest.
        QTimer::singleShot(120, this, [this, reply, seconds, deadline] {
            if (!m_toolActive)
                return reply(failure("device_gone", "The Flipper was unplugged."));
            waitForNfcCard(seconds, deadline, reply);
        });
        return;
    }
    const QString family = families.takeFirst();
    // An ISO 15693 inventory, an ISO 14443-B request, a FeliCa poll.
    const QString bytes = family == "15" ? "260100" : family == "14b" ? "050000" : "0600FFFF0100";
    enqueue({QString("raw -p %1 -c -d %2").arg(family, bytes), nullptr, 5000,
             [this, families, family, seconds, deadline, reply](const QString &output, const QString &error) {
        if (error == "device_gone") {
            m_toolActive = false;
            return reply(failure(error, "The Flipper was unplugged."));
        }
        if (!error.isEmpty()) {
            if (m_device)
                m_device->write("\x03");
            m_queue.prepend({"", nullptr, 2000, nullptr});
            return leaveNfc(failure("timeout", "The Flipper stopped answering while looking for a card."), reply);
        }
        const QJsonObject card = Analysis::parseNfcProbe(family, output);
        if (card.isEmpty())
            return probeNfcFamilies(families, seconds, deadline, reply);
        dumpNfcCard(card, reply);
    }});
}

void Flipper::dumpNfcCard(const QJsonObject &card, Reply reply) {
    // Only readers whose result the firmware sets properly are asked for.
    const QString family = card.value("family").toString();
    const QString protocol = family == "14b" ? QString("14_3b") : family == "felica" ? QString("felica")
                           : family == "15" ? QString()
                           : Analysis::nfcDumpProtocol(card.value("sak").toString().toInt(nullptr, 16));
    if (protocol.isEmpty())
        return leaveNfc({{"ok", true}, {"data", Analysis::nfcRead(card, {})}}, reply);
    enqueue({QString("dump -p %1 -f %2 -t 5000").arg(protocol, NfcDumpPath), nullptr, 20000,
             [this, reply, card](const QString &dump, const QString &error) {
        if (error == "device_gone") {
            m_toolActive = false;
            return reply(failure(error, "The Flipper was unplugged."));
        }
        if (!error.isEmpty()) {
            if (m_device)
                m_device->write("\x03");
            m_queue.prepend({"", nullptr, 2000, nullptr});
        }
        // The card itself is known either way; the dump adds what it holds.
        // When it fails (a Classic card without known keys, most often),
        // say so beside the facts rather than failing the read.
        QJsonObject facts = Analysis::nfcRead(card, {});
        if (!dump.contains("Dump saved")) {
            const QString said = Analysis::nfcDumpError(dump);
            facts["contents"] = "not read" + (said.isEmpty() ? QString() : ": " + said);
            return leaveNfc({{"ok", true}, {"data", facts}}, reply);
        }
        m_nfcDumped = true;
        leaveNfc({{"ok", true}, {"data", facts}}, reply);
    }});
}

// Back out to the main prompt, pick up the dump if one was saved, put the
// light out, and answer.
void Flipper::leaveNfc(const QJsonObject &result, Reply reply) {
    enqueue({"exit", nullptr, 3000, [this, result, reply](const QString &, const QString &error) {
        if (error == "device_gone") {
            m_toolActive = false;
            return reply(failure(error, "The Flipper was unplugged."));
        }
        const auto answer = [this, reply](const QJsonObject &result) {
            captureLight(false);
            if (result.value("ok").toBool())
                caughtLight();
            m_toolActive = false;
            reply(result);
        };
        if (!m_nfcDumped)
            return answer(result);
        m_nfcDumped = false;
        enqueue({"storage read " + NfcDumpPath, nullptr, 20000, [this, result, answer](const QString &content, const QString &readError) {
            if (readError == "device_gone") {
                m_toolActive = false;
                return answer(failure(readError, "The Flipper was unplugged."));
            }
            enqueue({"storage remove " + NfcDumpPath, nullptr, 3000, nullptr});
            const QJsonObject card = result.value("data").toObject();
            QJsonObject facts = Analysis::nfcRead(card, Analysis::parseStorageRead(content));
            if (!facts.contains("file"))
                facts["contents"] = "not read: the dump couldn't be read back";
            answer({{"ok", true}, {"data", facts}});
        }});
    }});
}

void Flipper::listenSubghz(QList<qint64> frequencies, int seconds, QJsonArray heard, Reply reply) {
    if (frequencies.isEmpty()) {
        captureLight(false);
        m_toolActive = false;
        int packets = 0;
        for (const auto &band : heard)
            packets += band.toObject().value("packets").toInt();
        if (packets > 0)
            caughtLight();
        return reply({{"ok", true}, {"data", QJsonObject{
            {"kind", "subghz"}, {"protocol", "Sub-GHz listen"}, {"listened_s_each", seconds}, {"bands", heard},
            {"summary", QString("Sub-GHz listen, %1 packets on %2 frequencies").arg(packets).arg(heard.size())}}}});
    }
    const qint64 hz = frequencies.takeFirst();
    // Device 0 is the Flipper's built-in radio.
    Operation listen{QString("subghz rx %1 0").arg(hz), nullptr, seconds * 1000 + 1500, nullptr};
    listen.listen = true;
    listen.done = [this, frequencies, seconds, heard, hz, reply](const QString &output, const QString &error) mutable {
        if (error == "device_gone") {
            m_toolActive = false;
            return reply(failure(error, "The Flipper was unplugged."));
        }
        QJsonObject band = Analysis::parseSubghzListen(output);
        band["frequency_mhz"] = hz / 1e6;
        heard << band;
        listenSubghz(frequencies, seconds, heard, reply);
    };
    enqueue(listen);
}

void Flipper::surveyFiles(const QString &folder, QJsonArray entries, QJsonArray done, int skipped, Reply reply) {
    if (entries.isEmpty()) {
        m_toolActive = false;
        QJsonObject data{{"path", folder}, {"files", done}};
        if (skipped > 0)
            data["not_read"] = QString("%1 more files were over 64 KB or past the first 30.").arg(skipped);
        return reply({{"ok", true}, {"data", data}});
    }
    const QString name = entries.takeAt(0).toObject().value("name").toString();
    const QString path = folder + "/" + name;
    if (!Analysis::storagePathAllowed(path))
        return surveyFiles(folder, entries, done, skipped + 1, reply);
    enqueue({"storage read " + path, nullptr, 20000,
             [this, folder, entries, done, skipped, name, reply](const QString &content, const QString &error) mutable {
        if (error == "device_gone") {
            m_toolActive = false;
            return reply(failure(error, "The Flipper was unplugged."));
        }
        const QByteArray bytes = Analysis::parseStorageRead(content);
        if (!error.isEmpty() || bytes.isNull())
            return surveyFiles(folder, entries, done, skipped + 1, reply);
        const QJsonObject facts = Analysis::describeFile(name, bytes);
        QJsonObject entry{{"name", name}, {"type", facts.value("protocol")}, {"size", facts.value("size")},
                          {"header", facts.value("header")}};
        if (name.endsWith(".ir", Qt::CaseInsensitive)) {
            QJsonArray signalList;
            for (const auto &value : Analysis::parseIrFile(bytes)) {
                const QJsonObject one = value.toObject();
                signalList << QJsonObject{{"name", one.value("name")},
                                          {"protocol", one.value("protocol").toString(one.value("type").toString())}};
            }
            entry["signals"] = signalList;
            entry.remove("header");
        }
        done << entry;
        surveyFiles(folder, entries, done, skipped, reply);
    }});
}

// Acts as a tag the user saved, for a set time. A .rfid key is emulated by
// type and data; a .nfc card from inside the nfc shell.
void Flipper::emulateSaved(const QString &path, int seconds, Reply reply) {
    const auto finished = [this, reply, path, seconds](const QString &output, const QString &error, const QString &kind) {
        m_toolActive = false;
        if (error == "device_gone")
            return reply(failure(error, "The Flipper was unplugged."));
        static const QRegularExpression colour("\x1b\\[[0-9;]*m");
        static const QRegularExpression refused(R"((?:Error:|Usage:|Unknown|Wrong|not supported)[^\r\n]*)");
        const auto match = refused.match(QString(output).remove(colour));
        if (match.hasMatch())
            return reply(failure("bad_args", "The Flipper wouldn't emulate that: " + match.captured().trimmed().left(160)));
        reply({{"ok", true}, {"data", QJsonObject{{"emulated", path}, {"type", kind}, {"seconds", seconds},
                                                 {"summary", path.section('/', -1)}}}});
    };
    if (path.endsWith(".rfid")) {
        enqueue({"storage read " + path, nullptr, 8000, [this, reply, path, seconds, finished](const QString &content, const QString &error) {
            const QString arguments = error.isEmpty() ? Analysis::rfidEmulateArguments(Analysis::parseStorageRead(content)) : QString();
            if (arguments.isEmpty()) {
                m_toolActive = false;
                return reply(failure(error == "device_gone" ? error : "bad_args",
                                     error == "device_gone" ? "The Flipper was unplugged." : "That isn't a saved RFID key the Flipper can emulate."));
            }
            Operation emulate{"rfid emulate " + arguments, nullptr, seconds * 1000, nullptr};
            emulate.listen = true;
            emulate.done = [finished](const QString &output, const QString &emulateError) { finished(output, emulateError, "125 kHz RFID"); };
            enqueue(emulate);
        }});
        return;
    }
    enqueue({"nfc", nullptr, 3000, [this, reply, path, seconds, finished](const QString &opened, const QString &error) {
        static const QRegularExpression colour("\x1b\\[[0-9;]*m");
        if (!error.isEmpty() || !QString(opened).remove(colour).contains("[nfc]")) {
            m_toolActive = false;
            return reply(failure(error == "device_gone" ? error : "not_supported",
                                 error == "device_gone" ? "The Flipper was unplugged."
                                 : opened.contains("NFC app is running") ? "The NFC app is open on the Flipper. Close it first."
                                 : "This Flipper's firmware can't emulate NFC from the command line."));
        }
        Operation emulate{"emulate -f " + path, nullptr, seconds * 1000, nullptr};
        emulate.listen = true;
        emulate.done = [this, finished](const QString &output, const QString &emulateError) {
            if (emulateError == "device_gone")
                return finished(output, emulateError, "NFC");
            enqueue({"exit", nullptr, 3000, [finished, output](const QString &, const QString &exitError) {
                finished(output, exitError == "device_gone" ? exitError : QString(), "NFC");
            }});
        };
        enqueue(emulate);
    }});
}

void Flipper::refreshStatus() {
    const auto read = [this](const QString &command) {
        enqueue({command, nullptr, 3000, [this](const QString &output, const QString &error) {
            if (!error.isEmpty())
                return;
            const QJsonObject values = Analysis::parseKeyValues(output);
            for (auto it = values.begin(); it != values.end(); ++it) {
                const QString key = it.key().toLower();
                if (key.contains("firmware") && key.contains("version"))
                    m_firmware = it.value().toString();
                else if (key.contains("charge") && key.contains("level"))
                    m_battery = it.value().toString().remove('%').toInt();
            }
            emit changed();
        }});
    };
    // Newer firmware groups these under `info`; older builds have
    // `device_info` and `power info`.
    read(m_commands.contains("info") ? "info device" : "device_info");
    read(m_commands.contains("info") ? "info power" : "power info");
}

bool Flipper::wifiCommandAllowed(const QString &command) {
    // Listening only. Nothing here transmits, and nothing collects other
    // people's devices or the handshakes used to crack passwords.
    return command == "scanap" || command == "sniffdeauth";
}

QString Flipper::wifiScript(const QString &command, int seconds) {
    if (!wifiCommandAllowed(command))
        return {};
    // One line, because it is typed into `storage write`. The board's
    // Marauder firmware talks at 230400 baud on the Flipper's USART pins.
    return QString("let s=require(\"serial\");s.setup(\"usart\",230400);s.write(\"stopscan\\n\");delay(300);"
                   "s.write(\"%1\\n\");let t=0;let n=0;while(t<%2&&n<400){let l=s.readln(200);"
                   "if(l===undefined){t++;}else{print(l);n++;}}"
                   "s.write(\"stopscan\\n\");delay(300);s.end();print(\"WEXXY_DONE\");")
        .arg(command)
        .arg(qBound(1, seconds, 60) * 5);
}

void Flipper::runScript(const QString &script, int timeoutMs,
                        std::function<void(const QString &, const QString &)> done) {
    const QString path = "/ext/apps_data/wexxy/wifi.js";
    enqueue({"storage mkdir /ext/apps_data/wexxy", nullptr, 3000, nullptr});
    enqueue({"storage remove " + path, nullptr, 3000, nullptr});
    Operation write{"storage write " + path, nullptr, 5000, nullptr};
    write.payload = script.toUtf8();
    enqueue(write);
    enqueue({"js " + path, nullptr, timeoutMs, done});
}

QJsonArray Flipper::tools() const {
    QJsonArray list;
    if (!connected())
        return list;
    const bool loader = m_commands.contains("loader");
    list << tool("flipper_status", loader ? "Firmware version and battery level of the connected Flipper Zero, and "
                                            "which app is running on it."
                                          : "Firmware version and battery level of the connected Flipper Zero.");
    if (m_commands.contains("rfid"))
        list << tool("rfid_read",
                     "Read a 125 kHz RFID tag held against the back of the Flipper. Returns the protocol, "
                     "the decoded fields, and a capture_id.",
                     timeoutProperty(15));
    if (m_commands.contains("nfc"))
        list << tool("nfc_read",
                     "Read a 13.56 MHz NFC card or tag held against the back of the Flipper. Returns the card "
                     "type, UID, ATQA and SAK, the text of the dump the Flipper made of it, and a capture_id.",
                     timeoutProperty(15));
    if (m_commands.contains("nfc") && m_commands.contains("rfid"))
        list << tool("identify_card",
                     "For a card, fob or tag when it isn't known which kind it is: tries 13.56 MHz NFC first, then "
                     "125 kHz RFID, and returns whichever answered, as nfc_read or rfid_read would.",
                     timeoutProperty(20));
    if (m_commands.contains("subghz"))
        list << tool("subghz_listen",
                     "Listen on the Flipper's sub-GHz radio and report the remotes and sensors it could decode: "
                     "garage and gate remotes, car fobs, weather stations, doorbells. Passive. Give a frequency to "
                     "listen there, or none to try the common ones in turn (315, 433.92, 868.35 and 915 MHz). "
                     "Returns what was heard on each, as the Flipper printed it, and a capture_id.",
                     {{"frequency_mhz", QJsonObject{{"type", "number"}, {"description", "Such as 433.92. Omit to try the common ones."}}},
                      {"seconds", QJsonObject{{"type", "integer"}, {"description", "How long to listen on each frequency, 2 to 30, default 6"}}}});
    if (m_commands.contains("ir"))
        list << tool("ir_receive",
                     "Wait for one press of an infrared remote pointed at the Flipper. Returns the protocol, "
                     "address, command, and a capture_id. A signal the Flipper can't decode comes back as RAW "
                     "with its recorded timings; set raw to get the recorded timings of any press, for a "
                     "signal card that shows what was really received or to compare two presses.",
                     QJsonObject{{"timeout_s", timeoutProperty(15).value("timeout_s")},
                                 {"raw", QJsonObject{{"type", "boolean"}}}});
    if (m_commands.contains("storage")) {
        const QJsonObject path{{"path", QJsonObject{{"type", "string"}, {"description", "A path on the SD card, starting with /ext"}}}};
        list << tool("list_files", "List a folder on the Flipper's SD card, such as /ext/subghz, /ext/nfc, "
                                   "/ext/infrared or /ext/lfrfid.", path);
        list << tool("survey_files",
                     "Read every saved file in one folder of the SD card (up to 30, each up to 64 KB) and say what "
                     "each one is: its type, its first fields, and for infrared remotes the signals with their "
                     "protocols. For questions about the collection as a whole, such as which saved remotes are NEC.",
                     path);
        list << tool("pull_file", "Copy one saved file (up to 256 KB) from the Flipper's SD card into the capture "
                                  "library and the sandbox. Returns what kind of file it is and a capture_id.", path);
    }
    if (m_commands.contains("js") && m_commands.contains("storage")) {
        const QJsonObject seconds{{"seconds", QJsonObject{{"type", "integer"}, {"description", "How long to listen, 3 to 30, default 8"}}}};
        list << tool("wifi_scan", "Listen for nearby Wi-Fi access points with the Mayhem board on the Flipper "
                                  "(Marauder firmware). Passive: it only hears the beacons networks broadcast. "
                                  "Returns each network's name, BSSID, channel and signal strength, and flags a "
                                  "name carried by more than one BSSID (duplicate_ssid), the shape of an evil twin.", seconds);
        list << tool("wifi_deauth_watch", "Listen for Wi-Fi deauthentication frames with the Mayhem board, to tell "
                                          "whether someone nearby is knocking devices off a network. Passive. Returns "
                                          "how many deauth frames were in the air and which BSSIDs they named most, so "
                                          "you can see whether your own network is the one being targeted.", seconds);
    }
    if (m_commands.contains("storage") && (m_commands.contains("rfid") || m_commands.contains("nfc")))
        list << tool("emulate_saved",
                     "Have the Flipper act as a tag or card the user saved on its SD card, for a short while, so "
                     "they can hold it to their own reader. Takes a .rfid file from /ext/lfrfid or a .nfc file from "
                     "/ext/nfc. The user is asked to confirm each time.",
                     {{"path", text("The saved file, such as /ext/lfrfid/Front_door.rfid")},
                      {"seconds", QJsonObject{{"type", "integer"}, {"description", "How long to emulate, 2 to 60, default 20"}}}},
                     "control");
    if (loader) {
        list << tool("list_apps",
                     "The apps this Flipper can open: the built-in ones, and the ones installed on its SD card "
                     "with their category and path. Give a query to keep only names containing it.",
                     {{"query", text("Part of an app name, such as camera or esp")}});
        list << tool("open_app",
                     "Open an app on the Flipper, as if picked from its menu. It fails while another app is "
                     "running; close that one first.",
                     {{"app", text("A built-in app's name exactly as list_apps gives it, or an installed app's path")},
                      {"file", text("Optional: a file on the SD card for the app to open, such as a saved remote")}},
                     "control");
        list << tool("close_app", "Close the app running on the Flipper. Some apps only close with the back button.",
                     {}, "control");
    }
    if (m_commands.contains("input")) {
        QStringList presses = Keys;
        for (const QString &key : Keys)
            presses << "long_" + key;
        list << tool("press_buttons",
                     "Press the Flipper's buttons in order, as a finger would, to drive whatever is on its screen. "
                     "long_ holds the button. Look at the screen afterwards to see what happened.",
                     {{"buttons", QJsonObject{{"type", "array"}, {"maxItems", 30},
                                              {"items", QJsonObject{{"enum", QJsonArray::fromStringList(presses)}}}}}},
                     "control");
    }
    if (m_mirror)
        list << tool("look_at_screen", "See what the Flipper's screen shows right now, as a picture.");
    if (m_commands.contains("ir")) {
        list << tool("ir_send",
                     "Send one infrared signal from the Flipper. Either give protocol, address and command (as "
                     "ir_receive reports them), or give the path of a saved remote and the name of one of its "
                     "signals; with a path and no signal it lists the remote's signals instead of sending.",
                     {{"protocol", text("Such as NEC, Samsung32, RC5, SIRC")},
                      {"address", text("Hex, such as 0x04")},
                      {"command", text("Hex, such as 0x08")},
                      {"path", text("A saved remote on the SD card, such as /ext/infrared/Tv.ir")},
                      {"signal", text("The name of a signal in that remote, such as Power")}},
                     "control");
        list << tool("ir_universal",
                     "Use the Flipper's universal remote library: it sends every known code for one function, one "
                     "after another, which can take a minute. Without a signal it lists the functions a remote has.",
                     {{"remote", QJsonObject{{"enum", QJsonArray{"tv", "audio", "ac", "projector"}}}},
                      {"signal", text("A function from the list, such as Power or Vol_up")}},
                     "control");
    }
    return list;
}

void Flipper::cancelRead() {
    if (!m_toolActive)
        return;
    m_cancelRead = true;
    // A command that runs until it has caught something is stopped the way
    // it would be on catching it; the loops in between look at the flag.
    if (m_running && m_current.until && !m_interrupting && m_current.payload.isEmpty() && m_device) {
        m_interrupting = true;
        m_device->write("\x03");
        m_timeout.start(1500);
    }
}

void Flipper::call(const QString &name, const QJsonObject &args, Reply reply) {
    if (!connected())
        return reply(failure("device_gone", "No Flipper is connected."));
    if (m_toolActive)
        return reply(failure("busy", "The Flipper is busy with another command."));
    m_cancelRead = false;
    // Only what tools() lists right now can be asked for, whatever the name.
    bool offered = false;
    for (const auto &tool : tools())
        offered = offered || tool.toObject().value("name").toString() == name;
    if (!offered)
        return reply(failure("not_supported", QString("This Flipper has no %1 tool.").arg(name)));

    // Captures say what they are doing on the Flipper's own screen. The port
    // can't draw and capture at once, so it is a notice before (when the
    // screen is already being mirrored) and the outcome after.
    static const QHash<QString, QStringList> notices{
        {"rfid_read", {"RFID 125 kHz", "Hold a tag to my back"}},
        {"nfc_read", {"NFC", "Hold a card to my back"}},
        {"identify_card", {"What is it?", "Hold a card or tag to my back"}},
        {"ir_receive", {"Infrared", "Point a remote at me and press a button"}},
        {"subghz_listen", {"Sub-GHz", "Listening for remotes and sensors"}},
        {"emulate_saved", {"Emulating", "Hold me to the reader"}},
    };
    if (!notices.contains(name) || !m_mirror)
        return dispatch(name, args, reply);
    const Reply told = [this, reply, name](const QJsonObject &result) {
        if (m_mirror && m_device) {
            const QJsonObject data = result.value("data").toObject();
            m_bannerAfter = result.value("ok").toBool()
                ? bannerFrame(name == "emulate_saved" ? "Done" : "Got it!",
                              data.value("summary").toString(data.value("protocol").toString()).left(60))
                : bannerFrame("Nothing", result.value("error").toObject().value("message").toString().left(60));
        }
        reply(result);
    };
    if (m_mode != Rpc)
        return dispatch(name, args, told);
    m_toolActive = true;
    m_device->write(rpcVirtualDisplay(++m_commandId, bannerFrame(notices[name][0], notices[name][1])));
    QTimer::singleShot(900, this, [this, name, args, told, reply] {
        if (!m_toolActive) // unplugged meanwhile
            return reply(failure("device_gone", "The Flipper was unplugged."));
        m_toolActive = false;
        dispatch(name, args, told);
    });
}

void Flipper::dispatch(const QString &name, const QJsonObject &args, Reply reply) {
    const int seconds = qBound(1, args.value("timeout_s").toInt(name == "identify_card" ? 20 : 15), 60);

    if (name == "identify_card") {
        // NFC gets the first half of the time, RFID the rest.
        m_toolActive = true;
        const int half = qMax(2, seconds / 2);
        readNfc(half, [this, reply, seconds, half](const QJsonObject &nfc) {
            const QString code = nfc.value("error").toObject().value("code").toString();
            if (nfc.value("ok").toBool() || code == "device_gone" || m_cancelRead)
                return reply(nfc);
            m_toolActive = true;
            captureLight(true);
            enqueue({"rfid read", [](const QString &output) { return !Analysis::parseRfidRead(output).isEmpty(); },
                     (seconds - half) * 1000, [this, reply, seconds](const QString &output, const QString &error) {
                m_toolActive = false;
                if (error == "device_gone")
                    return reply(failure(error, "The Flipper was unplugged."));
                const QJsonObject facts = Analysis::parseRfidRead(output);
                captureLight(false);
                if (facts.isEmpty())
                    return reply(failure("timeout", QString("No NFC card or 125 kHz tag seen in %1 s.").arg(seconds)));
                caughtLight();
                reply({{"ok", true}, {"data", facts}});
            }});
        });
        return;
    }

    if (name == "subghz_listen") {
        const int each = qBound(2, args.value("seconds").toInt(6), 30);
        QList<qint64> frequencies{315000000, 433920000, 868350000, 915000000};
        if (args.contains("frequency_mhz")) {
            const qint64 hz = qRound64(args.value("frequency_mhz").toDouble() * 1e6);
            if (!subghzFrequencyAllowed(hz))
                return reply(failure("bad_args", "That frequency is outside what the Flipper's radio covers: "
                                                 "300-348, 387-464 and 779-928 MHz."));
            frequencies = {hz};
        }
        m_toolActive = true;
        captureLight(true);
        listenSubghz(frequencies, each, {}, reply);
        return;
    }

    if (name == "survey_files") {
        const QString folder = args.value("path").toString().trimmed();
        if (!Analysis::storagePathAllowed(folder))
            return reply(failure("bad_args", "That path can't be read. Paths start with /ext, and the folders "
                                             "holding keys and secrets are off limits."));
        m_toolActive = true;
        enqueue({"storage list " + folder, nullptr, 8000, [this, reply, folder](const QString &output, const QString &error) {
            if (!error.isEmpty() || output.contains("Storage error")) {
                m_toolActive = false;
                return reply(failure(error.isEmpty() ? "bad_args" : error,
                                     error == "device_gone" ? "The Flipper was unplugged." : "The Flipper has no folder at " + folder + "."));
            }
            QJsonArray files;
            int skipped = 0;
            for (const auto &value : Analysis::parseStorageList(output)) {
                const QJsonObject entry = value.toObject();
                if (entry.value("type").toString() != "file")
                    continue;
                if (files.size() >= 30 || entry.value("size").toInt() > 64 * 1024)
                    ++skipped;
                else
                    files << entry;
            }
            surveyFiles(folder, files, {}, skipped, reply);
        }});
        return;
    }

    if (name == "emulate_saved") {
        const QString path = args.value("path").toString().trimmed();
        const bool rfid = path.startsWith("/ext/lfrfid/") && path.endsWith(".rfid") && m_commands.contains("rfid");
        const bool nfc = path.startsWith("/ext/nfc/") && path.endsWith(".nfc") && m_commands.contains("nfc");
        if (!Analysis::storagePathAllowed(path) || (!rfid && !nfc))
            return reply(failure("bad_args", "Only a tag the user saved can be emulated: a .rfid file in /ext/lfrfid "
                                             "or a .nfc file in /ext/nfc."));
        m_toolActive = true;
        emulateSaved(path, qBound(2, args.value("seconds").toInt(20), 60), reply);
        return;
    }

    if (name == "flipper_status") {
        m_toolActive = true;
        refreshStatus();
        // Queued behind the two status reads, so it answers with fresh values.
        const bool loader = m_commands.contains("loader");
        enqueue({loader ? "loader info" : "", nullptr, 2000, [this, reply, loader](const QString &output, const QString &error) {
            m_toolActive = false;
            if (error == "device_gone")
                return reply(failure(error, "The Flipper was unplugged."));
            QJsonObject data{{"firmware", m_firmware}, {"battery_percent", m_battery}};
            if (loader)
                data["running_app"] = runningApp(output);
            reply({{"ok", true}, {"data", data}});
        }});
        return;
    }

    const auto gone = [](const QString &error) {
        return failure(error, error == "device_gone" ? "The Flipper was unplugged." : "The Flipper didn't answer.");
    };

    if (name == "list_apps" && m_commands.contains("loader")) {
        const QString query = args.value("query").toString().trimmed();
        m_toolActive = true;
        enqueue({"loader list", nullptr, 5000, [this, reply, gone, query](const QString &builtin, const QString &error) {
            if (!error.isEmpty()) {
                m_toolActive = false;
                return reply(gone(error));
            }
            const auto matching = [query](const QJsonArray &all, int limit, bool *cut) {
                QJsonArray kept;
                for (const auto &value : all) {
                    const QString label = value.isString() ? value.toString()
                                                           : value.toObject().value("path").toString();
                    if (!query.isEmpty() && !label.contains(query, Qt::CaseInsensitive))
                        continue;
                    if (kept.size() >= limit) {
                        *cut = true;
                        break;
                    }
                    kept << value;
                }
                return kept;
            };
            bool cut = false;
            const QJsonArray names = matching(Analysis::parseLoaderList(builtin), 80, &cut);
            if (!m_commands.contains("storage")) {
                m_toolActive = false;
                return reply({{"ok", true}, {"data", QJsonObject{{"built_in", names}}}});
            }
            enqueue({"storage tree /ext/apps", nullptr, 30000,
                     [this, reply, gone, names, matching, cut](const QString &tree, const QString &treeError) mutable {
                m_toolActive = false;
                if (treeError == "device_gone")
                    return reply(gone(treeError));
                QJsonObject data{{"built_in", names},
                                 {"installed", matching(Analysis::parseAppTree(tree), 60, &cut)}};
                if (cut)
                    data["note"] = "There are more than fit here. Give a query to narrow it down.";
                reply({{"ok", true}, {"data", data}});
            }});
        }});
        return;
    }

    if (name == "open_app" && m_commands.contains("loader")) {
        const QString app = args.value("app").toString().trimmed();
        const QString file = args.value("file").toString().trimmed();
        if (!Analysis::appNameAllowed(app))
            return reply(failure("bad_args", "That isn't an app name or the path of an installed app. list_apps has both."));
        if (!file.isEmpty() && !Analysis::storagePathAllowed(file))
            return reply(failure("bad_args", "That file can't be opened. Paths start with /ext, and the folders "
                                             "holding keys and secrets are off limits."));
        m_toolActive = true;
        QString command = "loader open \"" + app + "\"";
        if (!file.isEmpty())
            command += " " + file;
        enqueue({command, nullptr, 10000, [this, reply, gone, app](const QString &output, const QString &error) {
            if (!error.isEmpty()) {
                m_toolActive = false;
                return reply(gone(error));
            }
            // The loader prints nothing when the app started, and the reason
            // when it didn't.
            const QString said = Analysis::commandBody(output);
            if (!said.isEmpty()) {
                m_toolActive = false;
                return reply(failure("not_opened", said.section('\n', 0, 0).trimmed()));
            }
            enqueue({"loader info", nullptr, 3000, [this, reply, app](const QString &info, const QString &) {
                m_toolActive = false;
                reply({{"ok", true}, {"data", QJsonObject{{"opened", app}, {"running_app", runningApp(info)}}}});
            }});
        }});
        return;
    }

    if (name == "close_app" && m_commands.contains("loader")) {
        m_toolActive = true;
        enqueue({"loader close", nullptr, 8000, [this, reply, gone](const QString &output, const QString &error) {
            m_toolActive = false;
            if (!error.isEmpty())
                return reply(gone(error));
            const QString said = Analysis::commandBody(output).section('\n', 0, 0).trimmed();
            if (said.contains("manually"))
                return reply(failure("not_closed", said + ". Press back, or long_back, until it closes."));
            reply({{"ok", true}, {"data", QJsonObject{{"closed", said.contains("was closed")}, {"message", said}}}});
        }});
        return;
    }

    if (name == "press_buttons" && m_commands.contains("input")) {
        const QJsonArray buttons = args.value("buttons").toArray();
        if (buttons.isEmpty() || buttons.size() > 30)
            return reply(failure("bad_args", "buttons takes 1 to 30 presses."));
        QList<QPair<QString, bool>> presses;
        for (const auto &value : buttons) {
            QString key = value.toString();
            const bool held = key.startsWith("long_");
            if (held)
                key = key.mid(5);
            if (!Keys.contains(key))
                return reply(failure("bad_args", "Buttons are up, down, left, right, ok and back, or long_ and one of those."));
            presses << qMakePair(key, held);
        }
        m_toolActive = true;
        for (int i = 0; i < presses.size(); ++i) {
            // A real press is three events: down, the press itself, and up.
            const QString send = "input send " + presses[i].first + " ";
            enqueue({send + "press", nullptr, 3000, nullptr});
            enqueue({send + (presses[i].second ? "long" : "short"), nullptr, 3000, nullptr});
            Operation release{send + "release", nullptr, 3000, nullptr};
            release.pauseMs = 80;
            if (i == presses.size() - 1)
                release.done = [this, reply, gone, count = presses.size()](const QString &, const QString &error) {
                    m_toolActive = false;
                    if (!error.isEmpty())
                        return reply(gone(error));
                    reply({{"ok", true}, {"data", QJsonObject{{"pressed", int(count)}}}});
                };
            enqueue(release);
        }
        return;
    }

    if (name == "look_at_screen") {
        if (!m_mirror)
            return reply(failure("not_supported", "The screen isn't being mirrored right now."));
        m_toolActive = true;
        m_look = reply;
        m_lookTimeout.start();
        if (m_mode == Rpc && m_frameFresh)
            m_lookSettle.start();
        else
            enterRpc(); // no need to sit out the idle wait
        return;
    }

    if (name == "ir_send" && m_commands.contains("ir")) {
        const QString path = args.value("path").toString().trimmed();
        if (path.isEmpty()) {
            const QJsonObject sent{{"protocol", args.value("protocol")}, {"address", args.value("address")},
                                   {"command", args.value("command")}};
            const QString arguments = Analysis::irTxArguments(sent);
            if (arguments.isEmpty())
                return reply(failure("bad_args", "ir_send takes a protocol with a hex address and command, or the "
                                                 "path of a saved remote."));
            m_toolActive = true;
            return sendInfrared(arguments, sent, reply);
        }
        if (!Analysis::storagePathAllowed(path) || !path.endsWith(".ir") || !m_commands.contains("storage"))
            return reply(failure("bad_args", "A saved remote is an .ir file on the SD card, such as /ext/infrared/Tv.ir."));
        const QString wanted = args.value("signal").toString().trimmed();
        m_toolActive = true;
        enqueue({"storage read " + path, nullptr, 20000, [this, reply, gone, path, wanted](const QString &content, const QString &error) {
            const QByteArray bytes = Analysis::parseStorageRead(content);
            if (!error.isEmpty() || bytes.isNull()) {
                m_toolActive = false;
                return reply(error.isEmpty() ? failure("bad_args", "The Flipper has no file at " + path + ".") : gone(error));
            }
            QStringList names;
            QJsonObject found;
            for (const auto &value : Analysis::parseIrFile(bytes)) {
                const QString signalName = value.toObject().value("name").toString();
                names << signalName;
                if (found.isEmpty() && signalName.compare(wanted, Qt::CaseInsensitive) == 0)
                    found = value.toObject();
            }
            if (wanted.isEmpty()) {
                m_toolActive = false;
                return reply({{"ok", true}, {"data", QJsonObject{{"path", path}, {"signals", QJsonArray::fromStringList(names)}}}});
            }
            const QString arguments = Analysis::irTxArguments(found);
            if (arguments.isEmpty()) {
                m_toolActive = false;
                return reply(failure("bad_args", found.isEmpty() ? "That remote has no signal by that name. It has: " + names.join(", ")
                                                                 : QString("That signal can't be sent from here.")));
            }
            QJsonObject sent{{"path", path}, {"signal", found.value("name")}, {"type", found.value("type")}};
            if (found.contains("protocol"))
                sent["protocol"] = found.value("protocol");
            sendInfrared(arguments, sent, reply);
        }});
        return;
    }

    if (name == "ir_universal" && m_commands.contains("ir")) {
        static const QRegularExpression plain("^[A-Za-z0-9_+\\-]{1,31}$");
        const QString remote = args.value("remote").toString().trimmed();
        const QString wanted = args.value("signal").toString().trimmed();
        if (!plain.match(remote).hasMatch() || (!wanted.isEmpty() && !plain.match(wanted).hasMatch()))
            return reply(failure("bad_args", "ir_universal takes a remote (tv, audio, ac, projector) and one of its signals."));
        m_toolActive = true;
        if (wanted.isEmpty()) {
            enqueue({"ir universal list " + remote, nullptr, 15000, [this, reply, gone, remote](const QString &output, const QString &error) {
                m_toolActive = false;
                if (!error.isEmpty())
                    return reply(gone(error));
                const QString said = Analysis::commandBody(output);
                if (!said.contains("Valid signals"))
                    return reply(failure("bad_args", said.section('\n', 0, 0).trimmed()));
                QStringList names;
                for (const QString &line : said.section("Valid signals:", 1).split('\n', Qt::SkipEmptyParts))
                    if (!line.trimmed().isEmpty())
                        names << line.trimmed();
                reply({{"ok", true}, {"data", QJsonObject{{"remote", remote}, {"signals", QJsonArray::fromStringList(names)}}}});
            }});
            return;
        }
        // It runs through every code and then returns to the prompt; a
        // Ctrl+C at the prompt is harmless, and cuts it short on a timeout.
        enqueue({"ir universal " + remote + " " + wanted,
                 [](const QString &output) { return output.trimmed().endsWith(">:"); }, 120000,
                 [this, reply, gone, remote, wanted](const QString &output, const QString &error) {
            m_toolActive = false;
            if (error == "device_gone")
                return reply(gone(error));
            if (error == "timeout")
                return reply({{"ok", true}, {"data", QJsonObject{{"remote", remote}, {"signal", wanted},
                                                                 {"note", "Stopped after two minutes, before the end of the list."}}}});
            static const QRegularExpression count("Sending (\\d+) signal");
            const auto match = count.match(output);
            if (!match.hasMatch())
                return reply(failure("bad_args", Analysis::commandBody(output).section('\n', 0, 0).trimmed()));
            reply({{"ok", true}, {"data", QJsonObject{{"remote", remote}, {"signal", wanted},
                                                     {"codes_sent", match.captured(1).toInt()}}}});
        }});
        return;
    }

    if ((name == "list_files" || name == "pull_file") && m_commands.contains("storage")) {
        const QString path = args.value("path").toString().trimmed();
        if (!Analysis::storagePathAllowed(path))
            return reply(failure("bad_args", "That path can't be read. Paths start with /ext, and the folders "
                                             "holding keys and secrets are off limits."));
        m_toolActive = true;
        if (name == "list_files") {
            enqueue({"storage list " + path, nullptr, 8000, [this, reply, path](const QString &output, const QString &error) {
                m_toolActive = false;
                if (!error.isEmpty())
                    return reply(failure(error, error == "device_gone" ? "The Flipper was unplugged." : "The Flipper didn't answer."));
                if (output.contains("Storage error"))
                    return reply(failure("bad_args", "The Flipper has no folder at " + path + "."));
                reply({{"ok", true}, {"data", QJsonObject{{"path", path}, {"entries", Analysis::parseStorageList(output)}}}});
            }});
            return;
        }
        enqueue({"storage stat " + path, nullptr, 5000, [this, reply, path](const QString &output, const QString &error) {
            static const QRegularExpression size("File, size: (\\d+)(Ki?B|b)?");
            const auto match = size.match(output);
            if (!error.isEmpty() || !match.hasMatch()) {
                m_toolActive = false;
                return reply(failure(error.isEmpty() ? "bad_args" : error, "The Flipper has no file at " + path + "."));
            }
            const qint64 bytes = match.captured(1).toLongLong() * (match.captured(2).startsWith("K") ? 1024 : 1);
            if (bytes > 256 * 1024) {
                m_toolActive = false;
                return reply(failure("bad_args", QString("That file is %1 KB; the limit is 256 KB.").arg(bytes / 1024)));
            }
            enqueue({"storage read " + path, nullptr, 20000, [this, reply, path](const QString &content, const QString &readError) {
                m_toolActive = false;
                const QByteArray bytes = Analysis::parseStorageRead(content);
                if (!readError.isEmpty() || bytes.isNull())
                    return reply(failure(readError.isEmpty() ? "internal" : readError, "Couldn't read " + path + "."));
                const QString fileName = path.section('/', -1);
                QJsonObject facts = Analysis::describeFile(fileName, bytes);
                facts["flipper_path"] = path;
                facts["content_base64"] = QString::fromLatin1(bytes.toBase64());
                reply({{"ok", true}, {"data", facts}});
            }});
        }});
        return;
    }

    if ((name == "wifi_scan" || name == "wifi_deauth_watch") && m_commands.contains("js")) {
        const int listen = qBound(3, args.value("seconds").toInt(8), 30);
        const bool scan = name == "wifi_scan";
        m_toolActive = true;
        runScript(wifiScript(scan ? "scanap" : "sniffdeauth", listen), listen * 1000 + 15000,
                  [this, reply, scan, listen](const QString &output, const QString &error) {
            m_toolActive = false;
            if (error == "device_gone")
                return reply(failure(error, "The Flipper was unplugged."));
            // Marauder echoes each command with a leading #; without that
            // echo there is no Marauder board on the Flipper's pins.
            if (!output.contains("WEXXY_DONE") || !output.contains(scan ? "#scanap" : "#sniffdeauth"))
                return reply(failure("not_supported", "The Wi-Fi board didn't answer. It needs the Mayhem board "
                                                      "with Marauder firmware on the Flipper's GPIO pins."));
            if (scan) {
                const QJsonArray networks = Analysis::parseWifiScan(output);
                return reply({{"ok", true}, {"data", QJsonObject{
                    {"kind", "wifi"}, {"protocol", "802.11 beacons"}, {"listened_s", listen}, {"networks", networks},
                    {"summary", QString("Wi-Fi scan, %1 access points").arg(networks.size())}}}});
            }
            QJsonObject watch = Analysis::parseDeauthWatch(output);
            const int seen = watch.value("deauth_frames_seen").toInt();
            const QJsonArray targets = watch.value("targets").toArray();
            QString summary = QString("Deauth watch, %1 frames in %2 s").arg(seen).arg(listen);
            if (!targets.isEmpty())
                summary += QString(", most against %1").arg(targets.first().toObject().value("bssid").toString());
            watch["kind"] = "wifi";
            watch["protocol"] = "802.11 deauth watch";
            watch["listened_s"] = listen;
            watch["summary"] = summary;
            reply({{"ok", true}, {"data", watch}});
        });
        return;
    }

    if (name == "nfc_read" && m_commands.contains("nfc")) {
        m_toolActive = true;
        readNfc(seconds, reply);
        return;
    }

    const bool rfid = name == "rfid_read" && m_commands.contains("rfid");
    const bool infrared = name == "ir_receive" && m_commands.contains("ir");
    if (!rfid && !infrared)
        return reply(failure("not_supported", QString("This Flipper has no %1 tool.").arg(name)));

    const auto parse = rfid ? &Analysis::parseRfidRead : &Analysis::parseIrReceive;
    m_toolActive = true;
    captureLight(true);
    enqueue({rfid ? "rfid read" : args.value("raw").toBool() ? "ir rx raw" : "ir rx", [parse](const QString &output) { return !parse(output).isEmpty(); },
             seconds * 1000, [this, reply, parse, rfid, seconds](const QString &output, const QString &error) {
        m_toolActive = false;
        if (error == "device_gone")
            return reply(failure(error, "The Flipper was unplugged."));
        const QJsonObject facts = parse(output);
        captureLight(false);
        if (!facts.isEmpty())
            caughtLight();
        if (facts.isEmpty())
            return reply(failure("timeout", rfid ? QString("No tag seen in %1 s.").arg(seconds)
                                                 : QString("No remote press seen in %1 s.").arg(seconds)));
        reply({{"ok", true}, {"data", facts}});
    }});
}
