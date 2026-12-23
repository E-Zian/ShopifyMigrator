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
#include <QUuid>

#include <optional>

#include <windows.h>
#include <bcrypt.h>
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

constexpr auto kFileType = "ShopifyMigrator stores";
constexpr int kFileVersion = 1;
constexpr int kKeyRounds = 600'000; // makes guessing passwords slow; changing it needs a new kFileVersion
constexpr int kSaltSize = 16, kNonceSize = 12, kTagSize = 16;

UCHAR *bytes(QByteArray &data) { return reinterpret_cast<UCHAR *>(data.data()); }

QByteArray randomBytes(int size) {
    QByteArray result(size, 0);
    return BCryptGenRandom(nullptr, bytes(result), size, BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0 ? result : QByteArray();
}

QByteArray passwordKey(const QString &password, QByteArray salt) {
    QByteArray text = password.normalized(QString::NormalizationForm_C).toUtf8();
    QByteArray key(32, 0);
    BCRYPT_ALG_HANDLE hmac = nullptr;
    const bool ok = BCryptOpenAlgorithmProvider(&hmac, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) >= 0
                    && BCryptDeriveKeyPBKDF2(hmac, bytes(text), text.size(), bytes(salt), salt.size(), kKeyRounds,
                                             bytes(key), key.size(), 0) >= 0;
    if (hmac)
        BCryptCloseAlgorithmProvider(hmac, 0);
    return ok ? key : QByteArray();
}

// AES-256-GCM. Encrypting fills `tag`; decrypting fails if the key is wrong or anything was changed.
std::optional<QByteArray> aesGcm(bool encrypt, QByteArray key, QByteArray nonce, QByteArray &tag, QByteArray in) {
    BCRYPT_ALG_HANDLE aes = nullptr;
    BCRYPT_KEY_HANDLE handle = nullptr;
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = bytes(nonce);
    info.cbNonce = nonce.size();
    info.pbTag = bytes(tag);
    info.cbTag = tag.size();
    QByteArray out(in.size(), 0);
    ULONG written = 0;
    const bool ok = !key.isEmpty()
        && BCryptOpenAlgorithmProvider(&aes, BCRYPT_AES_ALGORITHM, nullptr, 0) >= 0
        && BCryptSetProperty(aes, BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(const_cast<wchar_t *>(BCRYPT_CHAIN_MODE_GCM)),
                             sizeof(BCRYPT_CHAIN_MODE_GCM), 0) >= 0
        && BCryptGenerateSymmetricKey(aes, &handle, nullptr, 0, bytes(key), key.size(), 0) >= 0
        && (encrypt ? BCryptEncrypt : BCryptDecrypt)(handle, bytes(in), in.size(), &info, nullptr, 0,
                                                     bytes(out), out.size(), &written, 0) >= 0;
    if (handle)
        BCryptDestroyKey(handle);
    if (aes)
        BCryptCloseAlgorithmProvider(aes, 0);
    if (!ok)
        return std::nullopt;
    return out;
}

QJsonObject toJson(const Store &s, const QString &secret) {
    return {{"id", s.id},
            {"name", s.name},
            {"domain", s.domain},
            {"auth", s.auth == Store::Auth::AccessToken ? "token" : "client"},
            {"clientId", s.clientId},
            {"secret", secret}};
}

// Everything but the secret, which is stored differently in each kind of file.
Store fromJson(const QJsonObject &o) {
    Store s;
    s.id = o["id"].toString();
    s.name = o["name"].toString();
    s.domain = normalizeDomain(o["domain"].toString());
    s.auth = o["auth"].toString() == "token" ? Store::Auth::AccessToken : Store::Auth::ClientCredentials;
    s.clientId = o["clientId"].toString();
    return s;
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

QByteArray exportStores(const QList<Store> &stores, const QString &password) {
    QJsonArray array;
    for (const Store &s : stores)
        array << toJson(s, password.isEmpty() ? QString() : s.secret);
    QJsonObject file{{"type", kFileType}, {"version", kFileVersion}};
    if (password.isEmpty()) {
        file["stores"] = array;
    } else {
        const QByteArray salt = randomBytes(kSaltSize), nonce = randomBytes(kNonceSize);
        QByteArray tag(kTagSize, 0);
        if (salt.isEmpty() || nonce.isEmpty())
            return {};
        const auto encrypted = aesGcm(true, passwordKey(password, salt), nonce, tag, QJsonDocument(array).toJson(QJsonDocument::Compact));
        if (!encrypted)
            return {};
        file["salt"] = QString::fromLatin1(salt.toBase64());
        file["nonce"] = QString::fromLatin1(nonce.toBase64());
        file["tag"] = QString::fromLatin1(tag.toBase64());
        file["encrypted"] = QString::fromLatin1(encrypted->toBase64());
    }
    return QJsonDocument(file).toJson();
}

QJsonObject openStoreFile(const QByteArray &bytes, QString *error) {
    const QJsonObject file = QJsonDocument::fromJson(bytes).object();
    if (file["type"].toString() != kFileType) {
        *error = "This is not a Shopify Migrator export file, or it is damaged.";
        return {};
    }
    if (file["version"].toInt() != kFileVersion) {
        *error = "This file was made by a different version of Shopify Migrator. Update the app and try again.";
        return {};
    }
    return file;
}

QList<Store> importStores(const QJsonObject &file, const QString &password, QString *error) {
    QJsonArray array = file["stores"].toArray();
    const bool encrypted = file.contains("encrypted");
    if (encrypted) {
        const auto part = [&](const char *key) { return QByteArray::fromBase64(file[key].toString().toLatin1()); };
        QByteArray tag = part("tag");
        const QByteArray salt = part("salt"), nonce = part("nonce");
        std::optional<QByteArray> text;
        if (tag.size() == kTagSize && salt.size() == kSaltSize && nonce.size() == kNonceSize)
            text = aesGcm(false, passwordKey(password, salt), nonce, tag, part("encrypted"));
        if (!text) {
            *error = "The password is wrong, or the file is damaged.";
            return {};
        }
        array = QJsonDocument::fromJson(*text).array();
    }

    QList<Store> stores;
    for (const QJsonValue &value : std::as_const(array)) {
        const QJsonObject o = value.toObject();
        Store s = fromJson(o);
        s.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        s.name = s.name.simplified();
        if (encrypted)
            s.secret = o["secret"].toString();
        if (s.name.isEmpty() || s.domain.isEmpty()) {
            *error = "This file is damaged: one of its stores has no name or no valid address.";
            return {};
        }
        stores << s;
    }
    if (stores.isEmpty())
        *error = "This file has no stores in it.";
    return stores;
}

int addMissingStores(QList<Store> &stores, const QList<Store> &imported) {
    const QList<Store> before = stores;
    for (Store s : imported) {
        if (std::any_of(before.begin(), before.end(), [&](const Store &b) { return b.domain == s.domain; }))
            continue;
        const QString name = s.name;
        const auto taken = [&](const Store &other) { return other.name.compare(s.name, Qt::CaseInsensitive) == 0; };
        for (int n = 2; std::any_of(stores.cbegin(), stores.cend(), taken); ++n)
            s.name = name + " (" + QString::number(n) + ")";
        stores << s;
    }
    return int(stores.size() - before.size());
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
    QStringList locked, missing;
    for (const QJsonValue &value : doc.array()) {
        const QJsonObject o = value.toObject();
        const QString secret = o["secret"].toString();
        Store s = fromJson(o);
        if (!secret.isEmpty())
            s.secret = QString::fromUtf8(unprotect(QByteArray::fromBase64(secret.toLatin1())));
        if (s.secret.isEmpty())
            (secret.isEmpty() ? missing : locked) << s.name;
        stores << s;
    }
    QStringList warnings;
    if (!locked.isEmpty())
        warnings << "Windows could not unlock the saved secret for: " + locked.join(", ")
                        + ". Open Manage stores and enter it again.";
    if (!missing.isEmpty())
        warnings << "No secret is saved yet for: " + missing.join(", ") + ". Open Manage stores and enter it.";
    *warning = warnings.join("\n");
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
        array << toJson(s, QString::fromLatin1(secret.toBase64()));
    }
    QDir().mkpath(QFileInfo(m_path).path());
    QSaveFile file(m_path);
    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(array).toJson()) < 0 || !file.commit()) {
        *error = "Your stores could not be saved: " + file.errorString();
        return false;
    }
    return true;
}
