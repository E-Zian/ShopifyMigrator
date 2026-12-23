#include "Store.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>

#include <windows.h>
#include <wincrypt.h>

namespace {

// Windows encrypts with a key tied to the signed-in user, so a copied file is useless elsewhere.
QByteArray protect(const QByteArray &plain) {
    DATA_BLOB in{DWORD(plain.size()), reinterpret_cast<BYTE *>(const_cast<char *>(plain.data()))};
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"ShopifyMigrator", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return {};
    const QByteArray result(reinterpret_cast<char *>(out.pbData), out.cbData);
    LocalFree(out.pbData);
    return result;
}

QByteArray unprotect(const QByteArray &cipher) {
    DATA_BLOB in{DWORD(cipher.size()), reinterpret_cast<BYTE *>(const_cast<char *>(cipher.data()))};
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return {};
    const QByteArray result(reinterpret_cast<char *>(out.pbData), out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return result;
}

} // namespace

QString normalizeDomain(const QString &input) {
    const QString text = input.trimmed().toLower();
    static const QRegularExpression admin("^(?:https?://)?admin\\.shopify\\.com/store/([a-z0-9][a-z0-9-]*)(?:[/?#].*)?$");
    static const QRegularExpression shop("^(?:https?://)?([a-z0-9][a-z0-9-]*)\\.myshopify\\.com(?:[/?#].*)?$");
    static const QRegularExpression bare("^[a-z0-9][a-z0-9-]*$");
    if (const auto m = admin.match(text); m.hasMatch())
        return m.captured(1) + ".myshopify.com";
    if (const auto m = shop.match(text); m.hasMatch())
        return m.captured(1) + ".myshopify.com";
    return bare.match(text).hasMatch() ? text + ".myshopify.com" : QString();
}

QList<Store> StoreRepository::load(QString *warning) const {
    QFile file(m_path);
    if (!file.exists())
        return {};
    if (!file.open(QIODevice::ReadOnly)) {
        *warning = "Your saved stores could not be read: " + file.errorString();
        return {};
    }
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    file.close();
    if (!doc.isArray()) {
        // Move it aside, so that the next save does not overwrite it.
        const QString backup = m_path + ".damaged-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss");
        QFile::rename(m_path, backup);
        *warning = "The saved stores file is damaged. It was kept as " + QDir::toNativeSeparators(backup);
        return {};
    }

    QList<Store> stores;
    QStringList locked;
    for (const QJsonValue &value : doc.array()) {
        const QJsonObject o = value.toObject();
        Store s;
        s.id = o["id"].toString();
        s.name = o["name"].toString();
        s.domain = normalizeDomain(o["domain"].toString());
        s.auth = o["auth"].toString() == "token" ? Store::Auth::AccessToken : Store::Auth::ClientCredentials;
        s.clientId = o["clientId"].toString();
        s.secret = QString::fromUtf8(unprotect(QByteArray::fromBase64(o["secret"].toString().toLatin1())));
        if (s.secret.isEmpty())
            locked << s.name;
        stores << s;
    }
    if (!locked.isEmpty())
        *warning = "Windows could not unlock the saved secret for: " + locked.join(", ")
                   + ". Open Manage stores and enter it again.";
    return stores;
}

bool StoreRepository::save(const QList<Store> &stores, QString *error) const {
    QJsonArray array;
    for (const Store &s : stores) {
        QByteArray secret;
        if (!s.secret.isEmpty()) {
            secret = protect(s.secret.toUtf8());
            if (secret.isEmpty()) {
                *error = "Windows could not encrypt the secret for " + s.name + ".";
                return false;
            }
        }
        array << QJsonObject{{"id", s.id},
                             {"name", s.name},
                             {"domain", s.domain},
                             {"auth", s.auth == Store::Auth::AccessToken ? "token" : "client"},
                             {"clientId", s.clientId},
                             {"secret", QString::fromLatin1(secret.toBase64())}};
    }
    QDir().mkpath(QFileInfo(m_path).path());
    QSaveFile file(m_path);
    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(array).toJson()) < 0 || !file.commit()) {
        *error = "Your stores could not be saved: " + file.errorString();
        return false;
    }
    return true;
}
