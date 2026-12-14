#pragma once

#include <QJsonArray>
#include <QJsonObject>

// What can be learned about a terminal window without asking the terminal:
// which window it is, and from /proc, what is running in it and where.
namespace Terminal {

bool isTerminal(const QString &windowClass);

// The terminal to read, from `hyprctl -j clients`: the window with that id,
// or with no id the terminal that had focus most recently. Empty when there
// is none.
QJsonObject pick(const QJsonArray &clients, const QString &window);

// What is running in the terminal whose process is `pid`: {"command",
// "cwd", "foreground_pid", "tmux"}. `tmux` is set when the foreground
// program is a tmux client, whose pane can be read as text. Empty when the
// terminal has no shell of its own to find (several windows sharing one
// process, as with a terminal server). `proc` is /proc; tests pass a copy.
QJsonObject inspect(qint64 pid, const QString &proc = "/proc");

}
