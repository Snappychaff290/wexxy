#include "notes.h"

#include <QDate>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

Notes::Notes(const QString &directory) : m_path(directory + "/notes.json") {
    QDir().mkpath(directory);
    QFile file(m_path);
    if (file.open(QIODevice::ReadOnly))
        m_notes = QJsonDocument::fromJson(file.readAll()).array();
}

int Notes::add(const QString &note, QString *error) {
    const QString text = note.simplified();
    const auto fail = [error](const QString &why) {
        if (error)
            *error = why;
        return -1;
    };
    if (text.isEmpty())
        return fail("There is nothing to remember.");
    if (text.size() > MaxLength)
        return fail(QString("A note is at most %1 characters; shorten it.").arg(MaxLength));
    if (m_notes.size() >= MaxNotes)
        return fail(QString("There are already %1 notes. Forget one that no longer matters first.").arg(MaxNotes));
    int id = 1;
    for (const auto &value : m_notes)
        id = qMax(id, value.toObject().value("id").toInt() + 1);
    m_notes << QJsonObject{{"id", id}, {"note", text}, {"saved", QDate::currentDate().toString(Qt::ISODate)}};
    save();
    return id;
}

bool Notes::remove(int id) {
    for (int i = 0; i < m_notes.size(); ++i) {
        if (m_notes.at(i).toObject().value("id").toInt() != id)
            continue;
        m_notes.removeAt(i);
        save();
        return true;
    }
    return false;
}

QString Notes::asPrompt() const {
    QStringList lines;
    for (const auto &value : m_notes) {
        const QJsonObject note = value.toObject();
        lines << QString("- [%1] %2 (saved %3)").arg(note.value("id").toInt())
                     .arg(note.value("note").toString(), note.value("saved").toString());
    }
    return lines.join("\n");
}

void Notes::save() const {
    QSaveFile file(m_path);
    if (file.open(QIODevice::WriteOnly)) {
        file.write(QJsonDocument(m_notes).toJson());
        file.commit();
    }
}
