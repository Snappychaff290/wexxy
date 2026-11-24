#pragma once

#include <QJsonArray>
#include <QHash>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>

class QNetworkReply;

// The dolphin's mind: one conversation with Claude over the Messages API.
// Each turn loops until the model calls the `respond` tool, which is the
// only way a reply reaches the window. Other tool calls are handed out
// through toolRequested() and come back through provideToolResult(), so the
// brain itself never touches hardware.
class Brain : public QObject {
    Q_OBJECT

public:
    explicit Brain(QObject *parent = nullptr);

    bool busy() const { return m_busy; }
    QString model() const { return m_local ? m_localModel : m_model; }
    // Local mode sends the same conversation to an Ollama server (its
    // Anthropic-compatible /v1/messages) instead of to Claude. Switching
    // starts the conversation over, carrying a short recap: one model's
    // thinking blocks mean nothing to the other.
    bool local() const { return m_local; }
    QString localUrl() const { return m_localUrl; }
    void setLocal(bool local, const QString &url, const QString &model);
    static constexpr const char *DefaultLocalUrl = "http://localhost:11434";
    static constexpr const char *DefaultLocalModel = "gemma4:26b";
    // Empty when a turn can be sent; otherwise what the user has to fix.
    QString problem() const;

    // Starts a turn. `tools` are the tool specs on offer right now (the
    // respond tool is added here) and `status` is the one-line Flipper state.
    void ask(const QString &text, const QJsonArray &tools, const QString &status, const QString &language);
    void provideToolResult(const QString &id, const QJsonObject &result);
    void cancel();

    static QJsonObject respondTool();
    // The mood and line of a respond call from the part of its JSON that
    // has streamed in so far; false until both are complete.
    static bool earlyLine(const QString &partialJson, QString *mood, QString *line);
    static QString systemPrompt(const QString &status, const QString &language);
    // `local` leaves out what only Claude's API knows: server-run tools
    // such as web search, the effort setting, and the fallback model.
    static QJsonObject buildRequest(const QString &model, const QString &system, const QJsonArray &tools,
                                    const QJsonArray &messages, bool local = false);
    // What a local model is told on top of the system prompt: the rules
    // smaller models most often slip on.
    static QString localNotes();
    // Local models drift from the respond schema in small ways (a mood that
    // isn't on the list, a line that runs long). This mends what can be
    // mended without changing what was said; validateRespond() still has
    // the last word.
    static QJsonObject repairRespond(const QJsonObject &input);
    // A plain-text answer from a local model, as the respond call it should
    // have been.
    static QJsonObject respondFromText(const QString &text);
    // True when `input` is a usable respond call; fills `error` otherwise.
    static bool validateRespond(const QJsonObject &input, QString *error);

    // Driving an app is look, press, look again, so a turn gets room for it.
    static constexpr int MaxToolRounds = 24;
    static constexpr int MaxTurns = 20;

signals:
    void busyChanged();
    void toolRequested(const QString &id, const QString &name, const QJsonObject &input);
    void responded(const QJsonObject &reply);
    // The reply's mood and spoken line, as soon as they have streamed in
    // and before its cards have: the dolphin can start talking.
    void lineReady(const QString &mood, const QString &line);
    // The turn ended without a usable reply: "confused" for a malformed one,
    // "worried" for an error the user should see.
    void failed(const QString &mood, const QString &message);

private:
    void send();
    void handle(QNetworkReply *reply);
    void finishMessage(const QJsonObject &body);
    // Takes what has arrived of a streamed reply and folds the complete
    // events into the message being rebuilt.
    void consume(QNetworkReply *reply);
    void streamEvent(const QJsonObject &event);
    void setBusy(bool busy);
    void fail(const QString &mood, const QString &message);
    // Asks the Ollama server whether the local model can take pictures.
    void checkLocalModel();

    QNetworkAccessManager m_network;
    QPointer<QNetworkReply> m_reply;
    QString m_model;
    bool m_local = false;
    QString m_localUrl = DefaultLocalUrl;
    QString m_localModel = DefaultLocalModel;
    // Until the server says otherwise, assume the model can see pictures.
    bool m_localSees = true;
    QJsonArray m_messages;
    QJsonArray m_tools;
    QString m_system;
    QJsonArray m_pendingResults;
    int m_awaiting = 0;
    int m_rounds = 0;
    int m_turns = 0;
    bool m_retried = false;
    bool m_busy = false;
    qsizetype m_turnStart = 0;
    QStringList m_recap;

    // A streamed reply being put back together.
    QByteArray m_stream;
    QJsonArray m_blocks;
    QHash<int, QString> m_partials;
    QString m_stopReason;
    QString m_streamError;
    bool m_streamDone = false;
    bool m_early = false;
};
