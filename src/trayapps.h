#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

// The little apps in the Sandbox tab of the user's Omarchy side tray (the
// snappy.sandbox plugin): one Python file each in ~/.config/omarchy/sandbox,
// shown there as a form with a Run button and the answer under it. The
// dolphin can write one when asked ("make me a random name picker"); the
// user opens, minimizes, edits and deletes them in the tray.
//
// Unlike run_command's walled-off sandbox, these run as the user when the
// user runs them, so writing one is asked about first.
class TrayApps {
public:
    static constexpr int MaxCode = 24000;
    static constexpr int MaxApps = 64;

    // The plugin's runner, which also checks a file without running it.
    // Without the plugin there is no tab to write apps for.
    static QString runnerPath();
    static bool available();

    // What the tool description tells the model about writing an app.
    static QString guide();

    // [{"name", "title"}] for the apps in `directory`.
    static QJsonArray list(const QString &directory);
    // An app's source, or a null string with `error` saying why not.
    static QString read(const QString &directory, const QString &name, QString *error = nullptr);

    // Checks a write before the user is asked about it: the name, the size,
    // and (with the plugin's runner, running none of the code) that it
    // would work as an app. {"name", "title", "code", "creates"}, or empty
    // with `error` worded for the model to fix it.
    static QJsonObject prepare(const QString &directory, const QJsonObject &input, QString *error = nullptr,
                               const QString &runner = runnerPath());
    static bool write(const QString &directory, const QJsonObject &prepared, QString *error = nullptr);

    // A dry run before the user is asked: the shell command that, inside
    // the dolphin's walled-off sandbox, runs the app once with its fields'
    // defaults (the runner as trayapp_runner.py, its drawing library as
    // trayapp_lib.py and the app as trayapp_trial.py must be in /work), and
    // what to make of the reply: {"ok": true, "showed"} or {"ok": false,
    // "error"}. It catches what reading the file can't, such as a drawing
    // call that doesn't exist.
    static QString libraryPath();
    static QString trialCommand();
    static QJsonObject trialResult(const QJsonObject &ran);

    // Has the tray open the Sandbox tab on this app: the card follows this
    // file, and a new stamp makes it look at the folder again.
    static void reveal(const QString &statePath, const QString &name);
};
