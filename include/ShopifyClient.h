#pragma once
#include "Store.h"

#include <QIODevice>
#include <QJsonArray>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QSet>
#include <QStringList>
#include <atomic>
#include <functional>
#include <memory>
#include <stdexcept>

using CancelFlag = std::shared_ptr<std::atomic<bool>>;

struct Cancelled {};

struct ApiError : std::runtime_error {
    explicit ApiError(const QString &message, bool fatal = false)
        : std::runtime_error(message.toStdString()), fatal(fatal) {}
    QString text() const { return QString::fromUtf8(what()); }
    bool fatal; // the store itself is unusable (bad token, wrong address), so carrying on is pointless
};

// Reads "a.b.c" out of nested JSON objects.
QJsonValue at(const QJsonValue &value, const QString &path);

// Which of the `needed` permissions are missing from a ShopInfo answer. A write_ permission includes reading.
QStringList missingScopes(const QJsonObject &shopInfo, const QStringList &needed);
inline const QStringList kStockScopes{"write_inventory", "read_locations"};
inline const QStringList kPublishScopes{"write_publications"};

// Blocking client for one store. Create and use it on a single worker thread.
class ShopifyClient {
public:
    ShopifyClient(Store store, CancelFlag cancel);

    const Store &store() const { return m_store; }

    // Runs a query or mutation and returns its "data". Throws ApiError or Cancelled.
    QJsonObject run(const char *graphql, const QJsonObject &variables = {});

    // Follows every page of the connection found at `path`. The query must take $after.
    QJsonArray runAll(const char *graphql, QJsonObject variables, const QString &path);

    void download(const QString &url, QIODevice *target);
    // `target` is a StagedMediaUploadTarget.
    void upload(const QJsonObject &target, const QString &fileName, const QString &mimeType, QIODevice *source);

    void pause(int ms) const;
    void checkCancelled() const;

    std::function<void(const QString &)> onWarning;

private:
    struct Reply {
        int status = 0;
        QByteArray body;
        QByteArray retryAfter;
        QString networkError;
    };
    // An interrupted write may or may not have happened, so writes are never aborted part-way.
    Reply wait(QNetworkReply *reply, bool abortable, QIODevice *target = nullptr) const;
    void refreshToken();

    Store m_store;
    CancelFlag m_cancel;
    QNetworkAccessManager m_network;
    QString m_token;
    QSet<QString> m_warned;
};
