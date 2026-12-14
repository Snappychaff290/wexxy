#include "spotify.h"

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimer>

namespace {

const QStringList Names{"spotify_search", "spotify_play", "spotify_queue", "spotify_control"};

// The same patterns spotify.sh checks; anything else never reaches it.
bool isId(const QString &id) {
    static const QRegularExpression pattern("^[A-Za-z0-9]{1,64}$");
    return pattern.match(id).hasMatch();
}

QString text(const QJsonValue &value) {
    QString s = value.toString().simplified();
    if (s.size() > Spotify::MaxText)
        s = s.left(Spotify::MaxText - 1) + QChar(0x2026);
    return s;
}

QString names(const QJsonValue &list) {
    QStringList out;
    for (const auto &value : list.toArray()) {
        const QString name = text(value.isObject() ? value.toObject().value("name") : value);
        if (!name.isEmpty())
            out << name;
        if (out.size() == 4)
            break;
    }
    return out.join(", ");
}

int seconds(const QJsonObject &track) {
    const QJsonValue duration = track.value("duration");
    if (duration.isObject())
        return duration.toObject().value("secs").toInt();
    return track.value("duration_ms").toInt() / 1000;
}

QJsonObject trackOf(const QJsonObject &t) {
    if (!isId(t.value("id").toString()))
        return {};
    const QJsonValue album = t.value("album");
    QJsonObject row{{"id", t.value("id").toString()},
                    {"name", text(t.value("name"))},
                    {"artists", names(t.value("artists"))},
                    {"album", text(album.isObject() ? album.toObject().value("name") : album)},
                    {"seconds", seconds(t)}};
    const QString albumId = album.toObject().value("id").toString();
    if (isId(albumId))
        row["album_id"] = albumId;
    return row;
}

QJsonObject collectionOf(const QString &kind, const QJsonObject &item) {
    if (!isId(item.value("id").toString()))
        return {};
    QJsonObject row{{"id", item.value("id").toString()}, {"name", text(item.value("name"))}};
    if (kind == "album") {
        row["artists"] = names(item.value("artists"));
        const QString year = item.value("release_date").toString().left(4);
        if (!year.isEmpty())
            row["year"] = year;
    } else if (kind == "playlist") {
        const QJsonValue owner = item.value("owner");
        const QString by = owner.isArray() ? text(owner.toArray().first())
                         : owner.isObject() ? text(owner.toObject().value("display_name"))
                                            : text(owner);
        if (!by.isEmpty())
            row["owner"] = by;
    }
    return row;
}

QJsonArray listOf(const QJsonValue &list, const std::function<QJsonObject(const QJsonObject &)> &make, int limit) {
    QJsonArray out;
    for (const auto &value : list.toArray()) {
        const QJsonObject row = make(value.toObject());
        if (!row.isEmpty())
            out << row;
        if (out.size() >= limit)
            break;
    }
    return out;
}

QJsonObject tool(const QString &name, const QString &description, const QJsonObject &properties,
                 const QStringList &required) {
    return {{"name", name},
            {"description", description},
            {"tier", name == "spotify_search" ? "read" : "control"},
            {"input_schema", QJsonObject{{"type", "object"},
                                         {"properties", properties},
                                         {"required", QJsonArray::fromStringList(required)}}}};
}

}

Spotify::Spotify(bool enabled, const QString &script, QObject *parent)
    : QObject(parent), m_script(script.isEmpty() ? defaultScript() : script) {
    if (!enabled)
        return;
    const QFileInfo info(m_script);
    m_enabled = info.isFile() && info.isExecutable()
        && !QStandardPaths::findExecutable("spotify_player").isEmpty();
}

QString Spotify::defaultScript() {
    return QDir::homePath() + "/.config/omarchy/plugins/snappy.visualizer/spotify.sh";
}

QJsonObject Spotify::failure(const QString &code, const QString &message) {
    return {{"ok", false}, {"error", QJsonObject{{"code", code}, {"message", message}}}};
}

bool Spotify::handles(const QString &name) { return Names.contains(name); }

QJsonArray Spotify::tools() const {
    if (!m_enabled)
        return {};
    const QJsonObject string{{"type", "string"}};
    QJsonArray list;
    list << tool("spotify_search",
                 "Search Spotify for songs, artists, albums and playlists. Returns ids to play with spotify_play "
                 "or queue with spotify_queue. Put the artist in the query when the user named one.",
                 {{"query", string}}, {"query"});
    list << tool("spotify_play",
                 "Play music on the user's Spotify, in the Spotify app on their desktop. kind \"track\" plays one "
                 "song (id), and then the songs in then_ids if given; \"album\", \"artist\" and \"playlist\" play "
                 "that whole thing (id), from start_track_id if given; \"liked\" plays the user's Liked Songs "
                 "(no id), shuffled if shuffle is true. To play a song and keep going with its album, use kind "
                 "\"album\" with the song's album_id and the song as start_track_id. Ids come from spotify_search.",
                 {{"kind", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"track", "album", "artist", "playlist", "liked"}}}},
                  {"id", string},
                  {"start_track_id", string},
                  {"then_ids", QJsonObject{{"type", "array"}, {"items", string}, {"maxItems", MaxTracks - 1}}},
                  {"shuffle", QJsonObject{{"type", "boolean"}}}},
                 {"kind"});
    list << tool("spotify_queue", "Add one song to the end of the user's Spotify queue, to play after what is on.",
                 {{"id", string}}, {"id"});
    list << tool("spotify_control",
                 "Control what Spotify is playing: pause, resume, next, previous, set the volume (volume, 0-100), "
                 "or status to find out what is playing and what is up next.",
                 {{"action", QJsonObject{{"type", "string"},
                                         {"enum", QJsonArray{"pause", "resume", "next", "previous", "volume", "status"}}}},
                  {"volume", QJsonObject{{"type", "integer"}, {"minimum", 0}, {"maximum", 100}}}},
                 {"action"});
    return list;
}

QStringList Spotify::playArguments(const QJsonObject &input, QString *error) {
    const auto fail = [error](const QString &why) {
        if (error)
            *error = why;
        return QStringList();
    };
    const QString kind = input.value("kind").toString();
    const QString id = input.value("id").toString().trimmed();
    if (kind == "liked")
        return input.value("shuffle").toBool() ? QStringList{"play-liked", "shuffle"} : QStringList{"play-liked"};
    if (!QStringList{"track", "album", "artist", "playlist"}.contains(kind))
        return fail("kind must be track, album, artist, playlist or liked.");
    if (!isId(id))
        return fail("That isn't a Spotify id. Use an id from spotify_search.");
    if (kind == "track") {
        QStringList args{"play-tracks", id};
        for (const auto &value : input.value("then_ids").toArray()) {
            const QString next = value.toString().trimmed();
            if (!isId(next))
                return fail("One of then_ids isn't a Spotify id.");
            if (args.size() > MaxTracks)
                return fail(QString("At most %1 songs can be played in one go.").arg(MaxTracks));
            args << next;
        }
        return args;
    }
    QStringList args{"play-context", kind, id};
    const QString start = input.value("start_track_id").toString().trimmed();
    if (!start.isEmpty()) {
        if (kind == "artist")
            return fail("start_track_id works with an album or a playlist, not an artist.");
        if (!isId(start))
            return fail("start_track_id isn't a Spotify id.");
        args << start;
    }
    return args;
}

QJsonObject Spotify::searchResults(const QByteArray &json) {
    const QJsonObject data = QJsonDocument::fromJson(json).object();
    return {{"tracks", listOf(data.value("tracks"), trackOf, PerKind)},
            {"artists", listOf(data.value("artists"), [](const QJsonObject &a) { return collectionOf("artist", a); }, PerKind)},
            {"albums", listOf(data.value("albums"), [](const QJsonObject &a) { return collectionOf("album", a); }, PerKind)},
            {"playlists", listOf(data.value("playlists"), [](const QJsonObject &p) { return collectionOf("playlist", p); }, PerKind)}};
}

QJsonObject Spotify::nowPlaying(const QByteArray &json) {
    const QJsonObject data = QJsonDocument::fromJson(json).object();
    const QJsonObject playing = trackOf(data.value("currently_playing").toObject());
    return {{"playing", playing.isEmpty() ? QJsonValue() : QJsonValue(playing)},
            {"up_next", listOf(data.value("queue"), trackOf, 5)}};
}

QJsonObject Spotify::failureFor(const QString &stderrText) {
    const QString code = stderrText.trimmed().section('\n', -1).trimmed();
    if (code == "no-active-device")
        return failure(code, "There is no Spotify app open to play on. Ask the user to open Spotify on their "
                             "desktop (you can offer to open it), then try again.");
    if (code == "player-unreachable" || code == "player-error")
        return failure(code, "The spotify_player daemon isn't answering. The user can start it with "
                             "`systemctl --user start spotify-player`.");
    if (code == "not-installed")
        return failure(code, "spotify_player isn't installed.");
    if (code == "not-logged-in")
        return failure(code, "Spotify isn't logged in. The user can log in with `spotify_player authenticate`.");
    if (code == "premium-required")
        return failure(code, "Spotify refused: controlling playback needs Spotify Premium.");
    if (code == "rate-limited")
        return failure(code, "Spotify is rate limiting requests. Try again in a little while.");
    if (code == "network")
        return failure(code, "Spotify couldn't be reached. Is the computer online?");
    return failure("spotify_error", code.isEmpty() ? QString("Spotify didn't answer.") : "Spotify said: " + code.left(200));
}

void Spotify::run(const QStringList &arguments, Output done) {
    auto *process = new QProcess(this);
    auto *limit = new QTimer(process);
    limit->setSingleShot(true);
    connect(limit, &QTimer::timeout, process, &QProcess::kill);
    connect(process, &QProcess::finished, this, [process, done](int code, QProcess::ExitStatus status) {
        process->deleteLater();
        done(status == QProcess::NormalExit ? code : -1, process->readAllStandardOutput(),
             process->readAllStandardError());
    });
    connect(process, &QProcess::errorOccurred, this, [process, done](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return; // anything else also ends in finished()
        process->deleteLater();
        done(-1, {}, "player-error");
    });
    process->start(m_script, arguments);
    process->closeWriteChannel();
    limit->start(45 * 1000);
}

void Spotify::call(const QString &name, const QJsonObject &input, Reply reply) {
    if (!m_enabled)
        return reply(failure("not_supported", "Spotify isn't set up on this computer."));
    if (name == "spotify_search") {
        const QString query = input.value("query").toString().simplified();
        if (query.isEmpty() || query.size() > 200)
            return reply(failure("bad_args", "Give a search of 1 to 200 characters."));
        return run({"search", query}, [reply](int code, const QByteArray &out, const QByteArray &err) {
            reply(code == 0 ? QJsonObject{{"ok", true}, {"data", searchResults(out)}} : failureFor(err));
        });
    }
    if (name == "spotify_play" || name == "spotify_queue") {
        QString error;
        QStringList args;
        if (name == "spotify_queue") {
            const QString id = input.value("id").toString().trimmed();
            if (!isId(id))
                return reply(failure("bad_args", "That isn't a Spotify id. Use an id from spotify_search."));
            args = {"queue-add", id};
        } else {
            args = playArguments(input, &error);
            if (args.isEmpty())
                return reply(failure("bad_args", error));
        }
        return run(args, [reply, name](int code, const QByteArray &, const QByteArray &err) {
            if (code != 0)
                return reply(failureFor(err));
            // Slide the side tray out on the Audio tab, where the song now
            // playing shows under the visualizer.
            if (name == "spotify_play")
                QProcess::startDetached("omarchy-shell", {"-q", "snappy.sidetray", "peek", "snappy.visualizer"});
            reply({{"ok", true}, {"data", QJsonObject{{"done", true}}}});
        });
    }
    if (name == "spotify_control")
        return control(input.value("action").toString(), input, reply);
    reply(failure("bad_args", "No such tool."));
}

QString Spotify::mprisService() {
    const QDBusConnectionInterface *bus = QDBusConnection::sessionBus().interface();
    if (!bus)
        return {};
    for (const QString &service : bus->registeredServiceNames().value())
        if (service.startsWith("org.mpris.MediaPlayer2.spotify"))
            return service;
    return {};
}

void Spotify::control(const QString &action, const QJsonObject &input, Reply reply) {
    if (action == "status") {
        return run({"key", "queue"}, [reply](int code, const QByteArray &out, const QByteArray &err) {
            reply(code == 0 ? QJsonObject{{"ok", true}, {"data", nowPlaying(out)}} : failureFor(err));
        });
    }
    if (action == "volume") {
        const int volume = input.value("volume").toInt(-1);
        if (volume < 0 || volume > 100)
            return reply(failure("bad_args", "volume is 0 to 100."));
        return run({"volume", QString::number(volume)}, [reply, volume](int code, const QByteArray &, const QByteArray &err) {
            reply(code == 0 ? QJsonObject{{"ok", true}, {"data", QJsonObject{{"volume", volume}}}} : failureFor(err));
        });
    }
    static const QHash<QString, QString> methods{{"pause", "Pause"}, {"resume", "Play"}, {"next", "Next"}, {"previous", "Previous"}};
    if (!methods.contains(action))
        return reply(failure("bad_args", "action must be pause, resume, next, previous, volume or status."));
    const QString service = mprisService();
    if (service.isEmpty())
        return reply(failure("no-active-device", "The Spotify app isn't open, so nothing is playing."));
    QDBusInterface player(service, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player");
    const QDBusMessage answer = player.call(methods.value(action));
    if (answer.type() == QDBusMessage::ErrorMessage)
        return reply(failure("spotify_error", "Spotify didn't take that: " + answer.errorMessage().left(200)));
    reply({{"ok", true}, {"data", QJsonObject{{"done", action}}}});
}
