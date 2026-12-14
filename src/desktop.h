#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <functional>

// The dolphin's view of the user's desktop, and his hands on it. Reading:
// which windows are open, a picture of the screen, one window, or an area
// the user drags out, the text they highlighted or copied, the apps
// installed, and their reminders. Acting: copying text to the clipboard,
// typing into a window, focusing, moving or closing windows, switching
// workspace, opening an app, file or link, and opening a terminal in a
// folder with a command running in it.
//
// Nothing runs on its own: each is a tool call made during a turn the user
// started, the backend shows every one of them with the reply, and the
// acting ones (those with a confirmKind) wait for the user's OK first.
//
// Windows come from Hyprland (hyprctl), pictures from grim, and text from
// wl-paste; a tool is offered only when its program is installed.
class Desktop : public QObject {
    Q_OBJECT

public:
    using Reply = std::function<void(const QJsonObject &)>;

    // Pictures are scaled so their longer side is at most this many pixels.
    static constexpr int MaxEdge = 1920;
    static constexpr int MaxText = 16 * 1024;

    // Tests pass false: no tools are offered and nothing is run.
    explicit Desktop(bool enabled = true, QObject *parent = nullptr);

    QJsonArray tools() const;
    // True for the names this class answers, offered right now or not.
    static bool handles(const QString &name);
    void call(const QString &name, const QJsonObject &input, Reply reply);

    // What the model is told about the windows, from `hyprctl -j clients`
    // and `hyprctl -j monitors`: {"windows": [...], "screens": [...]}.
    static QJsonObject windowsFrom(const QJsonArray &clients, const QJsonArray &monitors);
    // The grim arguments that capture `window` (an id from windowsFrom), or
    // the focused screen when it is empty. Fills `what` with a description
    // of what is captured; returns nothing and fills `error` when the window
    // doesn't exist or isn't showing.
    static QStringList grimArguments(const QJsonArray &clients, const QJsonArray &monitors, const QString &window,
                                     QString *what, QString *error);
    // A PNG no larger than MaxEdge on its longer side; empty if `png` isn't
    // a picture. `size` gets the size of what is returned.
    static QByteArray fitForModel(const QByteArray &png, QSize *size = nullptr);

    static QJsonObject failure(const QString &code, const QString &message);

    // The folder `given` names (~/x, x relative to home, or an absolute
    // path), canonical and inside `home`; empty when there is none, with
    // `closest` filled with folders of that name further down.
    static QString resolveFolder(const QString &given, const QString &home, QStringList *closest = nullptr);
    // Folders under `root` named `name` (any case), shallowest first, at
    // most 8, written with ~ for `root`.
    static QStringList foldersNamed(const QString &root, const QString &name, int depth = 4);
    // uwsm-app's arguments that open the user's terminal in `folder`,
    // running `command` in bash if there is one.
    static QStringList terminalArguments(const QString &folder, const QString &command);

    // Which of the user's permissions an acting tool needs ("clipboard",
    // "typing", "windows", "opening"); empty for tools that only read.
    static QString confirmKind(const QString &name);
    // The question put to the user before an acting tool runs:
    // {"summary", "detail"}.
    static QJsonObject describe(const QString &name, const QJsonObject &input);
    // The Hyprland dispatcher for a window action, or empty with `error`
    // set. `window` must be one of `clients`; workspaces are 1 to 10.
    static QString dispatcher(const QString &action, const QString &window, int workspace, const QJsonArray &clients,
                              QString *error);
    // Installed apps as [{"name", "id"}], from the desktop entries in
    // `directories`; ones hidden from launchers are left out.
    static QJsonArray appsIn(const QStringList &directories);
    // The id of the app a name means: an exact match, else the only one
    // containing it. Empty when none or several fit.
    static QString appFor(const QJsonArray &apps, const QString &name);

private:
    using Output = std::function<void(bool ok, const QByteArray &output)>;
    void run(const QString &program, const QStringList &arguments, Output done, const QByteArray &input = {},
             int timeoutMs = 8000);
    void capture(const QStringList &grimArguments, const QString &what, Reply reply);
    static QStringList appDirectories();
    // Both hyprctl listings, or a failure.
    void hyprland(std::function<void(const QJsonObject &failed, const QJsonArray &clients, const QJsonArray &monitors)> done);
    // The first terminal window not in `before`, checking for about six
    // seconds; empty if none appears.
    void awaitWindow(const QSet<QString> &before, int tries, std::function<void(const QJsonObject &)> found);

    bool m_windows = false;
    bool m_pictures = false;
    bool m_text = false;
    bool m_copy = false;
    bool m_type = false;
    bool m_region = false;
    bool m_open = false;
    bool m_reminders = false;
    bool m_terminal = false;
};
