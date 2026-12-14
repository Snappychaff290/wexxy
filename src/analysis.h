#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

// Deterministic code decodes, the AI explains. Everything here is a pure
// function with no I/O: it turns what the Flipper printed into structured
// facts, and the model is only ever handed those facts.
namespace Analysis {

// The 64-bit EM4100 frame for five data bytes, as '0'/'1' characters: nine
// header ones, ten nibbles each with an even row parity, four column
// parities, and a stop zero.
QString em4100Frame(const QByteArray &data);

// The reverse, checking every parity. Returns false on a malformed frame.
bool em4100Decode(const QString &frame, QByteArray *data);

// Facts about a 125 kHz read: protocol, raw hex, and for the protocols we
// know, the decoded fields with their byte ranges and labelled bit groups.
QJsonObject lfrfid(const QString &protocol, const QByteArray &data);

// Facts about a decoded infrared press ("NEC", address, command).
QJsonObject infrared(const QString &protocol, quint32 address, quint32 command);

// What the Flipper's `rfid read` printed, turned into lfrfid() facts. Empty
// when no tag line is in the output yet.
QJsonObject parseRfidRead(const QString &output);

// The card the nfc shell's `raw -s` selected, from the line it prints on
// activation: {"uid" (spaced hex), "atqa", "sak"}. Empty when no card
// answered.
QJsonObject parseNfcActivation(const QString &output);

// The cards `raw` can find without a select step: an ISO 15693 inventory
// ("15"), an ISO 14443-B request ("14b") and a FeliCa poll ("felica"). Each
// returns {"uid", "family"} from the answer's bytes, or empty. The layouts
// come from the standards; unlike the 14443-A path these have not been
// checked against real cards.
QJsonObject parseNfcProbe(const QString &family, const QString &output);

// The bytes after "Rx:" in what `raw` printed.
QByteArray parseNfcRx(const QString &output);

// What `subghz rx` printed while it listened: {"packets", "heard"}; or
// {"error"} when it never started listening.
QJsonObject parseSubghzListen(const QString &output);

// What follows `rfid emulate ` for a saved .rfid key file: its key type and
// data, such as "EM4100 1A00C0FFEE". Empty when the file isn't one.
QString rfidEmulateArguments(const QByteArray &file);

// Which protocol to ask `dump -p` for, going by the card's SAK byte: "mfu",
// "mfc" or "14_4a", or empty when it says nothing useful. The dump is never
// left to pick for itself: its own scan crashes the Flipper on card types
// its tables have no name for (bank cards), and several of its readers
// report their result from memory they never set.
QString nfcDumpProtocol(int sak);

// Facts about a card from parseNfcActivation(), filled out with the .nfc
// file a dump saved when there is one (`file` may be empty).
QJsonObject nfcRead(const QJsonObject &card, const QByteArray &file);

// Why a `dump` saved nothing: its "Error: ..." text, or empty.
QString nfcDumpError(const QString &dumpOutput);

// The same for `ir rx`.
QJsonObject parseIrReceive(const QString &output);

// What kind of security a capture's technology has, as plain facts for the
// user and for reports: {"level" (high, medium, low, info or unknown: how
// easily it is copied or replayed), "security", "why", "advice"}. It speaks
// about the kind of tag, card or remote, not about one system's setup.
// Empty when there is nothing to say.
QJsonObject assess(const QJsonObject &facts);

// Two captures side by side: {"rows": [[name, a, b], ...], "differs":
// [bool per row], "bits_total", "bits_differing" when both carry bytes of
// the same length, "identical"}.
QJsonObject compare(const QJsonObject &a, const QJsonObject &b);

// What `storage list` printed: [{"name", "type": "file"|"dir", "size"}].
QJsonArray parseStorageList(const QString &output);

// The bytes `storage read` printed after its "Size: N" line, or a null
// array when the Flipper reported an error instead.
QByteArray parseStorageRead(const QString &output);

// True when a path may be listed or read: on the SD card, plainly named,
// and not one of the places that hold secrets (U2F keys, TOTP seeds, the
// internal-storage mirror).
bool storagePathAllowed(const QString &path);

// What a saved Flipper file is, from its "Filetype:" header and first keys.
QJsonObject describeFile(const QString &name, const QByteArray &content);

// Access points from a Marauder `scanap` run, strongest first, one per
// BSSID: {"ssid", "bssid", "channel", "frequency_mhz", "rssi"}. A network
// whose name is carried by more than one BSSID also gets "duplicate_ssid".
QJsonArray parseWifiScan(const QString &output);

// Deauthentication frames from a Marauder `sniffdeauth` run:
// {"deauth_frames_seen", "frames" (up to 50 raw lines), "targets" (the
// BSSIDs named most often, each with a frame count)}. Passive: the targets
// are who someone else is knocking off the air, read from frames already in
// the room, not anything this sends.
QJsonObject parseDeauthWatch(const QString &output);

// The signals in a saved .ir remote file. Decoded ones carry {"name",
// "type": "parsed", "protocol", "address", "command"} with the numbers as
// hex text; raw ones carry {"name", "type": "raw", "frequency",
// "duty_cycle" (percent), "samples"}.
QJsonArray parseIrFile(const QByteArray &content);

// What follows `ir tx ` to send one of those signals, or to send a decoded
// signal given as protocol, address and command. Empty when it can't be sent.
QString irTxArguments(const QJsonObject &signal);

// The app names `loader list` printed, built-in apps and settings alike.
QJsonArray parseLoaderList(const QString &output);

// The installed apps in a `storage tree /ext/apps` listing:
// [{"name", "category", "path"}], one per .fap file.
QJsonArray parseAppTree(const QString &output);

// True when `app` can be handed to `loader open`: a plain app name, or the
// path of a .fap under /ext/apps.
bool appNameAllowed(const QString &app);

// What a command printed, without the echoed command line and the prompt.
QString commandBody(const QString &output);

// "key : value" lines from `info device` and `info power`.
QJsonObject parseKeyValues(const QString &output);

}
