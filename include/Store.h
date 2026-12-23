#pragma once
#include <QList>
#include <QString>

struct Store {
    enum class Auth { ClientCredentials, AccessToken };

    QString id;
    QString name;
    QString domain; // always "<shop>.myshopify.com"
    Auth auth = Auth::ClientCredentials;
    QString clientId; // only for ClientCredentials
    QString secret;   // client secret or access token
    QString testUrl;  // never saved; lets the tests use a local server

    QString baseUrl() const { return testUrl.isEmpty() ? "https://" + domain : testUrl; }
};

// Accepts "shop", "shop.myshopify.com" and pasted admin links. Returns "" for anything else,
// so that a token can only ever be sent to a myshopify.com address.
QString normalizeDomain(const QString &input);

class StoreRepository {
public:
    explicit StoreRepository(QString path) : m_path(std::move(path)) {}

    // `warning` is set when something could not be read; the readable stores are still returned.
    QList<Store> load(QString *warning) const;
    bool save(const QList<Store> &stores, QString *error) const;

private:
    QString m_path;
};
