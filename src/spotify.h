#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <functional>

// Music, through the Spotify browser in the Audio tab of the user's Omarchy
// side tray (the snappy.visualizer plugin). Its spotify.sh does the work:
// it holds no login of its own but borrows the spotify_player daemon's, and
// plays on a real Spotify Connect device, normally the desktop app. Pausing
// and skipping go straight to that app over MPRIS (D-Bus).
//
// Spotify's names and titles are data from the internet: they are flattened
// and cut short before the model sees them, and ids are checked against the
// same strict pattern spotify.sh uses before anything is run.
class Spotify : public QObject {
    Q_OBJECT

public:
    using Reply = std::function<void(const QJsonObject &)>;

    static constexpr int PerKind = 6;     // search results of each kind
    static constexpr int MaxTracks = 50;  // what spotify.sh takes in one go
    static constexpr int MaxText = 120;

    // Tests pass false: no tools are offered and nothing is run. `script`
    // overrides where spotify.sh is looked for.
    explicit Spotify(bool enabled = true, const QString &script = {}, QObject *parent = nullptr);

    QJsonArray tools() const;
    static bool handles(const QString &name);
    void call(const QString &name, const QJsonObject &input, Reply reply);

    // The spotify.sh arguments for a spotify_play input, or none with
    // `error` saying what is wrong with it.
    static QStringList playArguments(const QJsonObject &input, QString *error);
    // spotify.sh's search output, cut down to what the model needs:
    // {"tracks", "artists", "albums", "playlists"}, each at most PerKind.
    static QJsonObject searchResults(const QByteArray &json);
    // spotify.sh's `key queue` output as {"playing", "up_next"}.
    static QJsonObject nowPlaying(const QByteArray &json);
    // spotify.sh's one-line error, as a failure the model can act on.
    static QJsonObject failureFor(const QString &stderrText);
    static QJsonObject failure(const QString &code, const QString &message);

    static QString defaultScript();

private:
    using Output = std::function<void(int exitCode, const QByteArray &out, const QByteArray &err)>;
    void run(const QStringList &arguments, Output done);
    void control(const QString &action, const QJsonObject &input, Reply reply);
    static QString mprisService();

    QString m_script;
    bool m_enabled = false;
};
