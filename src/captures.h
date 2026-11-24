#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSqlDatabase>

// The capture library: every read becomes a row in captures.db, so "what was
// that tag from earlier?" has an answer and byte cards can render from the
// real data instead of from text the model typed.
class Captures : public QObject {
    Q_OBJECT

public:
    explicit Captures(const QString &directory = {}, QObject *parent = nullptr);
    ~Captures() override;

    bool isOpen() const { return m_error.isEmpty(); }
    QString error() const { return m_error; }
    // Where pulled files are kept, beside the database.
    QString directory() const { return m_directory; }

    // Stores the facts from an analysis and returns the new capture's id, or
    // -1 when the library can't be written.
    int add(const QJsonObject &facts);
    QJsonObject get(int id) const;
    QJsonArray search(const QString &query, int limit = 10) const;
    // Gives a capture a name the user can ask for it by ("gym fob").
    bool setLabel(int id, const QString &label);
    // Earlier captures of the same kind carrying the same bytes: the same
    // tag or card read before.
    QJsonArray sameAs(const QString &kind, const QString &rawHex, int exceptId) const;

private:
    QString m_connection;
    QString m_directory;
    QString m_error;
};
