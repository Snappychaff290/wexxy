#pragma once

#include <QFileSystemWatcher>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <functional>

// The only part of the app that touches the Flipper Zero. It owns the USB
// serial port, speaks the Flipper's text CLI, and decides which tools exist:
// the AI can only ask for what tools() lists, so it never has a direct line
// to the radio. Tools carry a tier: "read" ones only read and listen,
// "control" ones drive the Flipper the way its owner would by hand: opening
// and closing apps, pressing its buttons, and sending infrared.
class Flipper : public QObject {
    Q_OBJECT

public:
    // {"ok": true, "data": {...}} or {"ok": false, "error": {"code", "message"}}.
    using Reply = std::function<void(const QJsonObject &)>;

    // With watch set, plugging a Flipper in (USB 0483:5740) opens it and
    // unplugging closes it. Tests leave it off and attach() a fake port.
    explicit Flipper(bool watch = true, QObject *parent = nullptr);
    ~Flipper() override;

    bool connected() const { return m_device && m_ready; }
    // True when this Flipper's firmware has the `buzzer` command, so chirps
    // can come out of its own speaker.
    bool canBeep() const { return connected() && m_commands.contains("buzzer"); }
    bool busy() const { return m_running; }
    QString firmware() const { return m_firmware; }
    int battery() const { return m_battery; }
    QString problem() const { return m_problem; }

    QJsonArray tools() const;
    void call(const QString &name, const QJsonObject &args, Reply reply);

    // A picture for the Flipper's own screen: a framed title with a line or
    // two under it, as the 1024 bytes a virtual display takes (rows of 16
    // bytes, least significant bit leftmost).
    static QByteArray bannerFrame(const QString &title, const QString &line);
    // The RPC message that puts a frame on the Flipper's screen.
    static QByteArray rpcVirtualDisplay(quint32 commandId, const QByteArray &frame);
    // The frequencies sub-GHz listening may tune to, in Hz.
    static bool subghzFrequencyAllowed(qint64 hz);

    // One blip on the Flipper's speaker. Dropped when a tool is using the port.
    void beep(double hz, int ms);

    // The Flipper's screen is mirrored whenever the port is otherwise idle.
    // Its serial port speaks either the text CLI or protobuf RPC, never both,
    // so the stream pauses while a command runs and resumes afterwards.
    void setMirror(bool mirror);
    // Ends a read that is waiting for a tag, card or remote, as if its time
    // had run out. For the watch, which has to make way when the user asks
    // something.
    void cancelRead();
    static QByteArray rpcMessage(quint32 commandId, int field);
    // Pulls complete RPC messages off the front of `buffer` and returns the
    // screen frames among them (1024 bytes each, 128x64, one bit per pixel).
    static QList<QByteArray> takeFrames(QByteArray &buffer);

    // Takes over an open device (and ownership of it) and starts a session.
    void attach(QIODevice *device);
    void detach();

    static QJsonObject failure(const QString &code, const QString &message);
    // The one-line script the Flipper runs to drive the Wi-Fi board: it sends
    // a single fixed Marauder command, prints what comes back for `seconds`,
    // then stops the scan. `command` must be on the passive allow-list.
    static QString wifiScript(const QString &command, int seconds);
    static bool wifiCommandAllowed(const QString &command);

signals:
    void changed();
    void frame(const QByteArray &pixels);

private:
    struct Operation {
        QString command;
        // For commands that run until interrupted: true once the output
        // holds what we were waiting for. Null for commands that end alone.
        std::function<bool(const QString &)> until;
        int timeoutMs = 3000;
        std::function<void(const QString &output, const QString &errorCode)> done;
        // Text typed into a command that asks for it (`storage write`),
        // followed by Ctrl+C to finish.
        QByteArray payload;
        // A rest after the command, so the Flipper can redraw between
        // button presses.
        int pauseMs = 0;
        // For commands that run until interrupted and are wanted for the
        // whole time: when the time is up they are stopped, and what they
        // printed is the result rather than a timeout.
        bool listen = false;
    };

    void scan();
    void enqueue(Operation operation);
    void next();
    void received();
    void finish(const QString &errorCode);
    void refreshStatus();
    void runScript(const QString &script, int timeoutMs, std::function<void(const QString &, const QString &)> done);
    void enterRpc();
    void leaveRpc();
    // The LED on the Flipper itself: lit blue while it waits for a tag, card
    // or remote, then green for a moment if it caught one. On firmware
    // without the `led` command these do nothing.
    void captureLight(bool on);
    void caughtLight();
    void dispatch(const QString &name, const QJsonObject &args, Reply reply);
    void listenSubghz(QList<qint64> frequencies, int seconds, QJsonArray heard, Reply reply);
    void surveyFiles(const QString &folder, QJsonArray entries, QJsonArray done, int skipped, Reply reply);
    void emulateSaved(const QString &path, int seconds, Reply reply);
    void probeNfcFamilies(QStringList families, int seconds, qint64 deadline, Reply reply);
    void readNfc(int seconds, Reply reply);
    void waitForNfcCard(int seconds, qint64 deadline, Reply reply);
    void dumpNfcCard(const QJsonObject &card, Reply reply);
    void leaveNfc(const QJsonObject &result, Reply reply);
    bool m_nfcDumped = false;
    void sendInfrared(const QString &arguments, const QJsonObject &sent, Reply reply);
    void finishLook(const QJsonObject &result);

    enum Mode { Cli, EnteringRpc, Rpc, LeavingRpc };
    Mode m_mode = Cli;
    bool m_mirror = true;
    bool m_toolActive = false;
    bool m_cancelRead = false;
    bool m_recovering = false;
    int m_helpTries = 0;
    quint32 m_commandId = 0;
    QByteArray m_rpcBuffer;
    // Shown on the Flipper's screen the next time the port is back in RPC.
    QByteArray m_bannerAfter;
    QTimer m_idle, m_quiet;

    // look_at_screen waits for a frame newer than the last command.
    QByteArray m_lastFrame;
    bool m_frameFresh = false;
    Reply m_look;
    QTimer m_lookSettle, m_lookTimeout;

    QPointer<QIODevice> m_device;
    QString m_portName;
    bool m_ready = false;
    QSet<QString> m_commands;
    QString m_firmware;
    int m_battery = -1;
    QString m_problem;

    QList<Operation> m_queue;
    bool m_running = false;
    bool m_interrupting = false;
    Operation m_current;
    QString m_buffer;
    QTimer m_timeout, m_settle, m_health;
    QFileSystemWatcher m_watcher;
};
