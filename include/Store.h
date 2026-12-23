#pragma once
#include <QJsonObject>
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

// The contents of an export file, for moving stores to another PC. With a password everything is encrypted with it,
// secrets included. Without one the secrets are left out. Empty when Windows could not encrypt it.
QByteArray exportStores(const QList<Store> &stores, const QString &password);
// Checks that `bytes` is an export file. It needs a password if the result has "encrypted".
QJsonObject openStoreFile(const QByteArray &bytes, QString *error);
QList<Store> importStores(const QJsonObject &file, const QString &password, QString *error);
// Adds the imported stores whose address is not in the list yet and returns how many that were.
int addMissingStores(QList<Store> &stores, const QList<Store> &imported);

class StoreRepository {
public:
    explicit StoreRepository(QString path) : m_path(std::move(path)) {}

    // `warning` is set when something could not be read; the readable stores are still returned.
    QList<Store> load(QString *warning) const;
    bool save(const QList<Store> &stores, QString *error) const;

private:
    QString m_path;
};
