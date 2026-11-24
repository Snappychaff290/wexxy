#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QTimer>
#include <QVariantList>

#include "brain.h"
#include "captures.h"
#include "desktop.h"
#include "flipper.h"
#include "notes.h"
#include "sandbox.h"
#include "voice.h"
#include "wake.h"

// Ties the pieces together and is what QML sees: the dolphin's mood, the
// line it is saying, the cards under it, and the state of the Flipper, the
// microphone, and the model. Tool calls from the brain are routed here, so
// this is also where every read is saved to the capture library.
class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString mood READ mood NOTIFY moodChanged)
    Q_PROPERTY(QString label READ label NOTIFY moodChanged)
    Q_PROPERTY(QString line READ line NOTIFY lineChanged)
    Q_PROPERTY(int revealed READ revealed NOTIFY revealedChanged)
    Q_PROPERTY(QString heard READ heard NOTIFY heardChanged)
    Q_PROPERTY(QVariantList cards READ cards NOTIFY cardsChanged)
    Q_PROPERTY(QStringList followUps READ followUps NOTIFY cardsChanged)
    Q_PROPERTY(QString notice READ notice NOTIFY noticeChanged)
    Q_PROPERTY(bool flipperConnected READ flipperConnected NOTIFY statusChanged)
    Q_PROPERTY(QString firmware READ firmware NOTIFY statusChanged)
    Q_PROPERTY(int battery READ battery NOTIFY statusChanged)
    Q_PROPERTY(QString flipperProblem READ flipperProblem NOTIFY statusChanged)
    Q_PROPERTY(QString model READ model NOTIFY localChanged)
    Q_PROPERTY(bool localEnabled READ localEnabled NOTIFY localChanged)
    Q_PROPERTY(QString mic READ mic NOTIFY statusChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY statusChanged)
    Q_PROPERTY(bool muted READ muted NOTIFY mutedChanged)
    Q_PROPERTY(QByteArray screen READ screen NOTIFY screenChanged)
    Q_PROPERTY(bool flipperSpeaker READ flipperSpeaker NOTIFY statusChanged)
    Q_PROPERTY(bool flipperSpeakerWanted READ flipperSpeakerWanted NOTIFY mutedChanged)
    Q_PROPERTY(QString micProblem READ micProblem NOTIFY statusChanged)
    Q_PROPERTY(bool wakeEnabled READ wakeEnabled NOTIFY wakeChanged)
    Q_PROPERTY(bool wakeListening READ wakeListening NOTIFY wakeChanged)
    Q_PROPERTY(QString wakeProblem READ wakeProblem NOTIFY wakeChanged)
    Q_PROPERTY(QString wakePhrase READ wakePhrase NOTIFY wakeChanged)
    Q_PROPERTY(bool desktopEnabled READ desktopEnabled NOTIFY desktopChanged)
    Q_PROPERTY(QString confirmText READ confirmText NOTIFY confirmChanged)
    Q_PROPERTY(QString confirmDetail READ confirmDetail NOTIFY confirmChanged)
    Q_PROPERTY(bool webEnabled READ webEnabled NOTIFY desktopChanged)
    Q_PROPERTY(bool background READ background CONSTANT)

public:
    // Tests pass a temp directory for the capture library and no hardware.
    explicit Backend(const QString &dataDirectory = {}, bool hardware = true, QObject *parent = nullptr);

    QString mood() const { return m_mood; }
    QString label() const { return m_label; }
    QString line() const { return m_line; }
    int revealed() const { return m_revealed; }
    QString heard() const { return m_heard; }
    QVariantList cards() const { return m_cards; }
    QStringList followUps() const { return m_followUps; }
    QString notice() const { return m_notice; }
    bool flipperConnected() const { return m_flipper.connected(); }
    QString firmware() const { return m_flipper.firmware(); }
    int battery() const { return m_flipper.battery(); }
    QString flipperProblem() const { return m_flipper.problem(); }
    QString model() const { return m_brain.model(); }
    QString mic() const;
    bool busy() const { return m_brain.busy(); }
    bool muted() const { return m_muted; }
    // The connected Flipper's screen, as it streams it; empty when there is none.
    QByteArray screen() const { return m_screen; }
    // True when chirps are coming out of the Flipper's own speaker.
    bool flipperSpeaker() const { return m_flipperSpeaker && m_flipper.canBeep(); }
    bool flipperSpeakerWanted() const { return m_flipperSpeaker; }
    QString micProblem() const { return m_voice.listenProblem(); }
    bool wakeEnabled() const { return m_wakeEnabled; }
    bool wakeListening() const { return m_wake.listening(); }
    QString wakeProblem() const { return m_wakeEnabled ? m_wake.problem() : QString(); }
    QString wakePhrase() const { return m_wakePhrases.value(0); }
    // Started with --background: the window stays hidden until asked for,
    // and closing it leaves Wexxy running for the bar and the wake word.
    bool background() const { return m_background; }
    void setBackground(bool background) { m_background = background; }
    // The main window tells the backend when it is on screen, so a wake word
    // knows whether to bring up the little bar panel instead.
    Q_INVOKABLE void setWindowVisible(bool visible) { m_windowVisible = visible; }

    Q_INVOKABLE void say(const QString &text);
    Q_INVOKABLE void pttStart();
    Q_INVOKABLE void pttStop();
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void toggleMute();
    Q_INVOKABLE void toggleFlipperSpeaker();
    // Push-to-talk for the mouse: one click starts, the next sends.
    Q_INVOKABLE void pttToggle();
    // Hands-free: starts listening and sends the clip once you stop talking.
    // This is what the wake word and the key bind run.
    Q_INVOKABLE void listen();
    Q_INVOKABLE void toggleWake();
    void setWake(bool enabled);
    // The switch for his view of the desktop. Off, the windows, screen and
    // selection tools are neither offered to him nor run.
    bool desktopEnabled() const { return m_desktopEnabled; }
    Q_INVOKABLE void toggleDesktop() { setDesktop(!m_desktopEnabled); }
    void setDesktop(bool enabled);
    // Whether he may look things up on the web (a search run by Claude's
    // own servers, not from this machine).
    bool webEnabled() const { return m_webEnabled; }
    void setWeb(bool enabled);
    // The switch between Claude and a model on your own Ollama server.
    // Local, nothing goes to Claude, and there is no web search.
    bool localEnabled() const { return m_brain.local(); }
    Q_INVOKABLE void toggleLocal() { setLocal(!m_brain.local()); }
    void setLocal(bool enabled) { configureLocal(enabled, m_brain.localUrl(), m_localModel); }
    void configureLocal(bool enabled, const QString &url, const QString &model);

    // An action waiting for the user's OK: what it is, and the text or
    // target it would use. Empty when nothing is waiting.
    QString confirmText() const { return m_confirmText; }
    QString confirmDetail() const { return m_confirmDetail; }
    // "yes" runs it, "always" runs it and stops asking for that kind of
    // action, anything else refuses.
    Q_INVOKABLE void answerConfirm(const QString &answer);
    // The kinds of action that no longer ask, and forgetting them.
    QStringList trusted() const { return m_trusted; }
    void forgetTrust();
    Notes &notes() { return m_notes; }
    // Everything the bar plugin draws, as one JSON object.
    QJsonObject state() const;
    Q_INVOKABLE void setMood(const QString &mood, const QString &label = {});
    Q_INVOKABLE void speak(const QString &line, const QString &mood);
    Q_INVOKABLE void copyCard(int index);

    // The `wexxy say|ptt|mood|speak|status` commands, forwarded to the
    // running window.
    QJsonObject command(const QJsonObject &request);

    // Presents a reply: mood, chirped line, cards, and follow-ups.
    void show(const QJsonObject &reply);

    Flipper &flipper() { return m_flipper; }
    Sandbox &sandbox() { return m_sandbox; }
    Desktop &desktop() { return m_desktop; }
    // Runs one of the dolphin's tools and hands back its result. Public so
    // tests can call tools the way the brain does.
    void runTool(const QString &name, const QJsonObject &input, std::function<void(const QJsonObject &)> done);
    Captures &captures() { return m_captures; }
    QJsonArray tools() const;
    QString statusLine() const;
    // What he can see of the desktop this turn, for the system prompt.
    QString desktopLine() const;
    // Turns the model's cards into what the window draws; hex and bits cards
    // are filled from the capture library here.
    QVariantList resolveCards(const QJsonArray &cards) const;
    static QString cardMarkdown(const QVariantMap &card);

signals:
    void moodChanged();
    void lineChanged();
    void revealedChanged();
    void heardChanged();
    void cardsChanged();
    void noticeChanged();
    void statusChanged();
    void mutedChanged();
    void screenChanged();
    void wakeChanged();
    void desktopChanged();
    void localChanged();
    void confirmChanged();
    void stateChanged();
    void windowRequested(bool show);

private:
    QJsonObject keepCapture(QJsonObject result);
    void perform(const QString &name, const QJsonObject &input, std::function<void(const QJsonObject &)> done);
    bool runLocalTool(const QString &name, const QJsonObject &input, std::function<void(const QJsonObject &)> done);
    void setNotice(const QString &notice);

    Captures m_captures;
    Notes m_notes;
    Sandbox m_sandbox;
    // What he ran, pressed, sent or looked at this turn, shown as a card
    // with the reply.
    QVariantList m_commandLog;
    Flipper m_flipper;
    Desktop m_desktop;
    Brain m_brain;
    Voice m_voice;
    Wake m_wake;
    bool m_wakeEnabled = false;
    // False in tests, which must not write this machine's settings.
    bool m_persist = true;
    bool m_desktopEnabled = true;
    bool m_webEnabled = true;
    QString m_localModel;
    QStringList m_trusted;
    QString m_confirmText, m_confirmDetail, m_confirmKind;
    std::function<void(bool)> m_confirmed;
    QTimer m_confirmTimeout;
    QStringList m_wakePhrases;
    bool m_background = false;
    bool m_windowVisible = false;
    QJsonObject m_animations;
    QString m_framesDirectory;
    QString m_mood = "idle";
    QString m_label;
    QString m_line;
    int m_revealed = 0;
    QString m_heard;
    // The line already being spoken, from before the reply's cards arrived.
    QString m_spokenEarly;
    QVariantList m_cards;
    QStringList m_followUps;
    QString m_notice;
    bool m_muted = false;
    bool m_flipperSpeaker = true;
    QByteArray m_screen;
    double m_volume = 0.6;
    QTimer m_rest, m_doze;
};
