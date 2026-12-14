#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QSet>
#include <QUrl>
#include <functional>

class QHostAddress;

// The web, for when Wexxy thinks on a local model. Claude's servers run his
// searches and fetch his pages for him; a local server can't, so this does
// both from here.
//
// Searching fetches a results page (DuckDuckGo's plain HTML one, which needs
// no key or account) and hands back titles, addresses and snippets. Only the
// search words leave the machine.
//
// Fetching reads one page as text. Two walls keep a page's own words from
// steering it somewhere they shouldn't:
//  - he can only fetch an address he was given: one from his search results
//    or one the user typed. An address he made up, or found inside a page,
//    is refused, so text on a page can't have him carry data off in a URL.
//  - nothing on this machine or its home network is fetched, whoever asks
//    and wherever a redirect leads.
//
// Everything that comes back is text from the internet: it is flattened and
// cut short before the model sees it.
class WebSearch : public QObject {
    Q_OBJECT

public:
    using Reply = std::function<void(const QJsonObject &)>;

    static constexpr int MaxResults = 6;
    static constexpr int MaxQuery = 200;
    static constexpr int MaxTitle = 120;
    static constexpr int MaxSnippet = 320;
    static constexpr int MaxPerTurn = 3; // as many as Claude's servers allow him
    static constexpr int MaxFetchesPerTurn = 3;
    static constexpr int MaxPage = 6000;           // characters of a page per call
    static constexpr int MaxDocument = 400 * 1000; // characters of a page kept at all
    static constexpr int MaxBytes = 12 * 1024 * 1024;
    static constexpr int MaxRedirects = 5;
    static constexpr int MaxKnown = 400;
    static constexpr auto DefaultUrl = "https://html.duckduckgo.com/html/";

    // `url` overrides where results are fetched from (tests, or
    // WEXXY_SEARCH_URL); the query is added to it as `q`.
    explicit WebSearch(const QString &url = {}, QObject *parent = nullptr);

    // The spec offered to a local model, under the name Claude's own has.
    static QJsonObject tool();
    // The results in a page of DuckDuckGo's HTML, adverts left out.
    static QJsonArray parse(const QString &html);
    static QJsonObject failure(const QString &code, const QString &message);

    void search(const QJsonObject &input, Reply reply);
    // A new turn starts with its searches and fetches unspent. Addresses in
    // what the user said become ones he may fetch.
    void startTurn(const QString &userText = {});

    // The spec for reading a page, again under the name Claude's own has.
    static QJsonObject fetchTool();
    // {"url", "title", "text", "offset", "length"} and, when there is more,
    // "next_offset".
    void fetch(const QJsonObject &input, Reply reply);
    bool mayFetch(const QString &url) const { return m_known.contains(key(QUrl(url.trimmed()))); }

    // A page of HTML as plain text, scripts and styling left out; `title`
    // gets the page's title.
    static QString pageText(const QString &html, QString *title = nullptr);
    // True for an address on this machine or a private network.
    static bool isPrivate(const QHostAddress &address);

    // Turns a PDF into text, calling back with it (or nothing if it can't).
    // Unset, PDFs can't be read. The daemon does it inside the sandbox.
    using PdfReader = std::function<void(const QByteArray &pdf, std::function<void(const QString &text)> done)>;
    void setPdfReader(PdfReader reader) { m_pdfReader = std::move(reader); }
    // Tests serve their pages from this machine.
    void setAllowPrivate(bool allow) { m_allowPrivate = allow; }

private:
    static QString key(const QUrl &url);
    void know(const QString &url);
    // `asked` is the key of the address he gave, which redirects leave behind.
    void hop(const QUrl &url, const QString &asked, int redirects, int offset, Reply reply);
    void get(const QUrl &url, const QString &asked, int redirects, int offset, Reply reply);
    void deliver(const QUrl &url, const QString &title, const QString &text, int offset, Reply reply);

    QNetworkAccessManager m_network;
    QString m_url;
    int m_used = 0;
    int m_fetched = 0;
    bool m_allowPrivate = false;
    PdfReader m_pdfReader;
    // Addresses he may fetch, oldest first for forgetting.
    QSet<QString> m_known;
    QStringList m_knownOrder;
    // The last page read, so reading on doesn't fetch it again.
    QString m_pageKey, m_pageTitle, m_pageText;
    QUrl m_pageUrl;
};
