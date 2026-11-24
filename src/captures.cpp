#include "captures.h"

#include <QDateTime>
#include <QDir>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QUuid>

namespace {

QJsonObject rowToJson(const QSqlQuery &query, bool withDecoded) {
    QJsonObject row{{"capture_id", query.value(0).toInt()},
                    {"timestamp", query.value(1).toString()},
                    {"kind", query.value(2).toString()},
                    {"protocol", query.value(3).toString()},
                    {"summary", query.value(4).toString()}};
    if (!query.value(5).toString().isEmpty())
        row["label"] = query.value(5).toString();
    if (withDecoded)
        row["data"] = QJsonDocument::fromJson(query.value(6).toByteArray()).object();
    return row;
}

}

Captures::Captures(const QString &directory, QObject *parent)
    : QObject(parent), m_connection("captures-" + QUuid::createUuid().toString(QUuid::WithoutBraces)) {
    const QString path = directory.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/wexxy"
        : directory;
    QDir().mkpath(path);
    m_directory = path;
    QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", m_connection);
    db.setDatabaseName(path + "/captures.db");
    if (!db.open()) {
        m_error = db.lastError().text();
        return;
    }
    QSqlQuery query(db);
    if (!query.exec("CREATE TABLE IF NOT EXISTS captures ("
                    "id INTEGER PRIMARY KEY AUTOINCREMENT, timestamp TEXT NOT NULL, kind TEXT NOT NULL,"
                    "protocol TEXT, summary TEXT, decoded TEXT NOT NULL)"))
        m_error = query.lastError().text();
    // Libraries from before captures could be named gain the column; on a
    // newer one this fails, harmlessly.
    query.exec("ALTER TABLE captures ADD COLUMN label TEXT");
}

bool Captures::setLabel(int id, const QString &label) {
    if (!isOpen())
        return false;
    QSqlQuery query(QSqlDatabase::database(m_connection));
    query.prepare("UPDATE captures SET label = ? WHERE id = ?");
    query.addBindValue(label.trimmed().left(80));
    query.addBindValue(id);
    return query.exec() && query.numRowsAffected() == 1;
}

QJsonArray Captures::sameAs(const QString &kind, const QString &rawHex, int exceptId) const {
    QJsonArray rows;
    static const QRegularExpression hex("^[0-9A-Fa-f]{2,}$");
    if (!isOpen() || !hex.match(rawHex).hasMatch())
        return rows;
    QSqlQuery query(QSqlDatabase::database(m_connection));
    query.prepare("SELECT id, timestamp, kind, protocol, summary, label FROM captures "
                  "WHERE kind = ? AND id != ? AND decoded LIKE ? ORDER BY id DESC LIMIT 5");
    query.addBindValue(kind);
    query.addBindValue(exceptId);
    query.addBindValue("%\"raw_hex\":\"" + rawHex.toUpper() + "\"%");
    if (query.exec())
        while (query.next())
            rows << rowToJson(query, false);
    return rows;
}

Captures::~Captures() {
    QSqlDatabase::database(m_connection).close();
    QSqlDatabase::removeDatabase(m_connection);
}

int Captures::add(const QJsonObject &facts) {
    if (!isOpen())
        return -1;
    QSqlQuery query(QSqlDatabase::database(m_connection));
    query.prepare("INSERT INTO captures (timestamp, kind, protocol, summary, decoded) VALUES (?, ?, ?, ?, ?)");
    query.addBindValue(QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    query.addBindValue(facts.value("kind").toString("unknown"));
    query.addBindValue(facts.value("protocol").toString());
    query.addBindValue(facts.value("summary").toString());
    query.addBindValue(QString::fromUtf8(QJsonDocument(facts).toJson(QJsonDocument::Compact)));
    return query.exec() ? query.lastInsertId().toInt() : -1;
}

QJsonObject Captures::get(int id) const {
    if (!isOpen())
        return {};
    QSqlQuery query(QSqlDatabase::database(m_connection));
    query.prepare("SELECT id, timestamp, kind, protocol, summary, label, decoded FROM captures WHERE id = ?");
    query.addBindValue(id);
    return query.exec() && query.next() ? rowToJson(query, true) : QJsonObject();
}

QJsonArray Captures::search(const QString &text, int limit) const {
    QJsonArray rows;
    if (!isOpen())
        return rows;
    QSqlQuery query(QSqlDatabase::database(m_connection));
    query.prepare("SELECT id, timestamp, kind, protocol, summary, label FROM captures "
                  "WHERE ? = '' OR kind LIKE ? OR protocol LIKE ? OR summary LIKE ? OR decoded LIKE ? OR label LIKE ? "
                  "ORDER BY id DESC LIMIT ?");
    query.addBindValue(text.trimmed());
    for (int column = 0; column < 5; ++column)
        query.addBindValue("%" + text.trimmed() + "%");
    query.addBindValue(limit);
    if (query.exec())
        while (query.next())
            rows << rowToJson(query, false);
    return rows;
}
