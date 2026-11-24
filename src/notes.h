#pragma once

#include <QJsonArray>
#include <QString>

// What the dolphin has been asked to remember between conversations: a
// short list of plain notes in one JSON file. They are shown to the model
// at the start of every turn, so they are kept few and short.
class Notes {
public:
    static constexpr int MaxNotes = 40;
    static constexpr int MaxLength = 300;

    explicit Notes(const QString &directory);

    // [{"id", "note", "saved"}], oldest first.
    QJsonArray all() const { return m_notes; }
    // The new note's id, or -1 with `error` saying why not.
    int add(const QString &note, QString *error = nullptr);
    bool remove(int id);
    // The notes as lines for the system prompt; empty when there are none.
    QString asPrompt() const;

private:
    void save() const;

    QString m_path;
    QJsonArray m_notes;
};
