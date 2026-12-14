#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QVariantList>
#include <functional>

// One folder the user has handed the dolphin for coding help. Until they do
// (`wexxy project PATH`), he has no way to see any of their files. Inside
// it he can list, read and search; change a file only after the user has
// seen the diff and said yes; and run only the exact commands the user put
// on the project's list (`wexxy project allow "bin/test"`). Neither the
// folder nor that list can be set by the dolphin himself. Files that hold
// secrets (.env, keys) and git's own folder are never read or written.
class Project : public QObject {
    Q_OBJECT

public:
    using Reply = std::function<void(const QJsonObject &)>;

    static constexpr int MaxFiles = 400;
    static constexpr int MaxRead = 32 * 1024;
    static constexpr int MaxOutput = 16 * 1024;

    // With `persist` false (tests) nothing is read from or written to this
    // machine's settings.
    explicit Project(bool persist = true, QObject *parent = nullptr);

    QString root() const { return m_root; }
    QStringList commands() const { return m_commands; }
    // An empty path takes the project away. The commands list starts empty
    // for a new folder.
    bool setRoot(const QString &path, QString *error = nullptr);
    bool allowCommand(const QString &command, QString *error = nullptr);
    bool forgetCommand(const QString &command);

    QJsonArray tools() const;
    static bool handles(const QString &name);
    // Everything but project_edit, which goes through prepareEdit and
    // applyEdit so the user can be asked in between.
    void call(const QString &name, const QJsonObject &input, Reply reply);

    // False for paths that leave the folder, git's internals, and files
    // that usually hold secrets.
    static bool pathAllowed(const QString &relative);
    // The absolute path of a file in the project, or empty with `error`
    // set. A symlink that leads outside is refused.
    QString resolve(const QString &relative, QString *error) const;

    // Works out an edit without making it: {"path", "before", "after",
    // "creates"}. `old_text` must occur exactly once in the file; with no
    // old_text the file must not exist yet and is created.
    QJsonObject prepareEdit(const QJsonObject &input, QString *error) const;
    // Writes a prepared edit, unless the file changed in the meantime.
    bool applyEdit(const QJsonObject &edit, QString *error) const;

    // A line diff as rows of [marker, text, line number]: "+" added, "-"
    // removed, " " unchanged context, "…" for a gap. Line numbers are the
    // new file's, or the old one's for removed lines.
    static QVariantList diff(const QString &before, const QString &after, int context = 2);
    static QString diffText(const QVariantList &rows, int limit = 40);
    static QJsonObject failure(const QString &code, const QString &message);

signals:
    void changed();

private:
    QStringList files() const;

    bool m_persist;
    QString m_root;
    QStringList m_commands;
};
