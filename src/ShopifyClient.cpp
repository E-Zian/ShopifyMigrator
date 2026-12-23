#include "ShopifyClient.h"

#include <QEventLoop>
#include <QHttpMultiPart>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QThread>
#include <QTimer>
#include <QUrlQuery>

namespace {
constexpr auto kApiPath = "/admin/api/2026-10/graphql.json";
constexpr int kTimeoutMs = 120'000;
constexpr int kMaxAttempts = 4;   // connection problems and server errors, reads only
constexpr int kMaxThrottles = 30; // Shopify asked us to slow down; the request was not run
}

QJsonValue at(const QJsonValue &value, const QString &path) {
    QJsonValue current = value;
    for (const QString &key : path.split('.'))
        current = current.toObject().value(key);
    return current;
}

QStringList missingScopes(const QJsonObject &shopInfo, const QStringList &needed) {
    QSet<QString> scopes;
    for (const QJsonValue &scope : at(shopInfo, "currentAppInstallation.accessScopes").toArray())
        scopes << scope["handle"].toString();
    QStringList result;
    for (const QString &scope : needed) {
        const bool viaWrite = scope.startsWith("read_") && scopes.contains("write_" + scope.mid(5));
        const bool viaOldName = scope == "write_publications" && scopes.contains("write_channels");
        if (!scopes.contains(scope) && !viaWrite && !viaOldName)
            result << scope;
    }
    return result;
}

ShopifyClient::ShopifyClient(Store store, CancelFlag cancel) : m_store(std::move(store)), m_cancel(std::move(cancel)) {
    m_network.setTransferTimeout(kTimeoutMs);
    if (m_store.auth == Store::Auth::AccessToken)
        m_token = m_store.secret;
}

void ShopifyClient::checkCancelled() const {
    if (*m_cancel)
        throw Cancelled{};
}

void ShopifyClient::pause(int ms) const {
    for (; ms > 0; ms -= 100) {
        checkCancelled();
        QThread::msleep(std::min(ms, 100));
    }
}

ShopifyClient::Reply ShopifyClient::wait(QNetworkReply *raw, bool abortable, QIODevice *target) const {
    const std::unique_ptr<QNetworkReply> reply(raw);
    QEventLoop loop;
    QTimer poll;
    QString writeError;
    QObject::connect(raw, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&poll, &QTimer::timeout, raw, [&] {
        if (abortable && *m_cancel)
            raw->abort();
    });
    if (target) {
        QObject::connect(raw, &QNetworkReply::readyRead, raw, [&] {
            const QByteArray chunk = raw->readAll();
            if (target->write(chunk) != chunk.size())
                writeError = target->errorString();
        });
    }
    poll.start(100);
    if (!raw->isFinished())
        loop.exec();

    if (abortable)
        checkCancelled();
    Reply result;
    result.status = raw->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    result.retryAfter = raw->rawHeader("Retry-After");
    result.body = raw->readAll();
    if (target && target->write(result.body) != result.body.size())
        writeError = target->errorString();
    if (!writeError.isEmpty())
        result.networkError = writeError;
    // A complete HTTP error response is judged by its status; anything else is a connection problem.
    else if (raw->error() != QNetworkReply::NoError && (result.status == 0 || result.status < 300))
        result.networkError = raw->errorString();
    return result;
}

void ShopifyClient::refreshToken() {
    if (m_store.secret.isEmpty())
        throw ApiError(m_store.name + ": no saved secret. Enter it again in Manage stores.", true);
    QNetworkRequest request(QUrl(m_store.baseUrl() + "/admin/oauth/access_token"));
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    const auto encoded = [](const QString &s) { return QUrl::toPercentEncoding(s); };
    const QByteArray body = "grant_type=client_credentials&client_id=" + encoded(m_store.clientId)
                            + "&client_secret=" + encoded(m_store.secret);

    Reply reply;
    for (int attempt = 1;; ++attempt) {
        reply = wait(m_network.post(request, body), true);
        const bool temporary = !reply.networkError.isEmpty() || reply.status >= 500 || reply.status == 429;
        if (!temporary || attempt == kMaxAttempts)
            break;
        pause(1000 * attempt);
    }
    if (!reply.networkError.isEmpty())
        throw ApiError(m_store.name + ": could not connect. " + reply.networkError, true);

    const QJsonObject json = QJsonDocument::fromJson(reply.body).object();
    m_token = json["access_token"].toString();
    if (reply.status == 200 && !m_token.isEmpty())
        return;
    if (reply.body.contains("shop_not_permitted"))
        throw ApiError(m_store.name + ": this app is not allowed on this store. The app and the store must belong to "
                                      "the same Shopify organization, and the app must be installed on the store.", true);
    const QString detail = json["error_description"].toString(json["error"].toString());
    throw ApiError(QString("%1: Shopify refused the Client ID and secret (HTTP %2%3).")
                       .arg(m_store.name).arg(reply.status).arg(detail.isEmpty() ? "" : ", " + detail), true);
}

QJsonObject ShopifyClient::run(const char *graphql, const QJsonObject &variables) {
    const QByteArray query = QByteArray(graphql).trimmed();
    const bool isMutation = query.startsWith("mutation");
    const QByteArray body = QJsonDocument(QJsonObject{{"query", QString::fromUtf8(query)}, {"variables", variables}})
                                .toJson(QJsonDocument::Compact);
    bool refreshed = false;
    int throttles = 0;
    for (int attempt = 1;;) {
        checkCancelled();
        if (m_token.isEmpty()) {
            refreshToken();
            refreshed = true;
        }
        QNetworkRequest request(QUrl(m_store.baseUrl() + kApiPath));
        request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        request.setRawHeader("X-Shopify-Access-Token", m_token.toUtf8());
        // Following a redirect would hand the token to another address.
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        const Reply reply = wait(m_network.post(request, body), !isMutation);

        if (!reply.networkError.isEmpty() || reply.status >= 500) {
            const QString reason = reply.networkError.isEmpty() ? QString("HTTP %1").arg(reply.status) : reply.networkError;
            if (isMutation)
                throw ApiError(m_store.name + ": the connection failed while saving (" + reason
                               + "). Check the store before you try again, because the change may have gone through.");
            if (attempt++ >= kMaxAttempts)
                throw ApiError(m_store.name + ": Shopify could not be reached. " + reason);
            pause(1000 * attempt);
            continue;
        }
        if (reply.status == 401 && m_store.auth == Store::Auth::ClientCredentials && !refreshed) {
            m_token.clear(); // these tokens last 24 hours
            continue;
        }
        if (reply.status == 401)
            throw ApiError(m_store.name + ": Shopify rejected the saved access token.", true);
        if (reply.status == 429 && ++throttles <= kMaxThrottles) {
            pause(std::max(1.0, reply.retryAfter.toDouble()) * 1000);
            continue;
        }
        if (reply.status == 404 || (reply.status >= 300 && reply.status < 400))
            throw ApiError(m_store.name + ": no store was found at " + m_store.domain + ".", true);
        if (reply.status != 200)
            throw ApiError(QString("%1: Shopify answered with HTTP %2.").arg(m_store.name).arg(reply.status),
                           reply.status == 402 || reply.status == 403 || reply.status == 423);

        const QJsonObject json = QJsonDocument::fromJson(reply.body).object();
        const QJsonArray errors = json["errors"].toArray();
        QStringList messages;
        bool throttled = false, onlyDenied = true;
        for (const QJsonValue &error : errors) {
            const QString code = at(error, "extensions.code").toString();
            throttled |= code == "THROTTLED";
            onlyDenied &= code == "ACCESS_DENIED";
            messages << error["message"].toString();
        }
        if (throttled && ++throttles <= kMaxThrottles) {
            const QJsonValue cost = at(json, "extensions.cost");
            const double missing = cost["requestedQueryCost"].toDouble() - at(cost, "throttleStatus.currentlyAvailable").toDouble();
            const double rate = std::max(1.0, at(cost, "throttleStatus.restoreRate").toDouble());
            pause(int(std::clamp(missing / rate, 1.0, 30.0) * 1000));
            continue;
        }
        const QJsonObject data = json["data"].toObject();
        if (json["errors"].isString())
            messages << json["errors"].toString();
        if (!messages.isEmpty() && (!onlyDenied || data.isEmpty() || errors.isEmpty()))
            throw ApiError(m_store.name + ": " + messages.join("; "));
        if (data.isEmpty())
            throw ApiError(m_store.name + ": Shopify sent an answer this app does not understand.");
        for (const QString &message : messages) {
            if (onWarning && !m_warned.contains(message))
                onWarning(m_store.name + ": " + message);
            m_warned << message;
        }
        return data;
    }
}

QJsonArray ShopifyClient::runAll(const char *graphql, QJsonObject variables, const QString &path) {
    QJsonArray all;
    for (;;) {
        const QJsonValue page = at(run(graphql, variables), path);
        // Treating an unreadable list as empty would silently drop data, or delete it on an update.
        if (!page.isObject())
            throw ApiError(m_store.name + ": could not read " + path + ". The app may be missing a permission.");
        for (const QJsonValue &node : page["nodes"].toArray())
            all << node;
        if (!at(page, "pageInfo.hasNextPage").toBool())
            return all;
        variables["after"] = at(page, "pageInfo.endCursor");
    }
}

void ShopifyClient::download(const QString &url, QIODevice *target) {
    const Reply reply = wait(m_network.get(QNetworkRequest(QUrl(url))), true, target);
    if (!reply.networkError.isEmpty() || reply.status != 200)
        throw ApiError("Download failed: "
                       + (reply.networkError.isEmpty() ? QString("HTTP %1").arg(reply.status) : reply.networkError));
}

void ShopifyClient::upload(const QJsonObject &target, const QString &fileName, const QString &mimeType, QIODevice *source) {
    QHttpMultiPart form(QHttpMultiPart::FormDataType);
    for (const QJsonValue &parameter : target["parameters"].toArray()) {
        QHttpPart part;
        part.setHeader(QNetworkRequest::ContentDispositionHeader,
                       QString("form-data; name=\"%1\"").arg(parameter["name"].toString()));
        part.setBody(parameter["value"].toString().toUtf8());
        form.append(part);
    }
    QHttpPart part;
    QString safeName = fileName;
    safeName.replace('"', '_');
    part.setHeader(QNetworkRequest::ContentTypeHeader, mimeType);
    part.setHeader(QNetworkRequest::ContentDispositionHeader,
                   QString("form-data; name=\"file\"; filename=\"%1\"").arg(safeName));
    source->seek(0);
    part.setBodyDevice(source);
    form.append(part);

    const Reply reply = wait(m_network.post(QNetworkRequest(QUrl(target["url"].toString())), &form), true);
    if (!reply.networkError.isEmpty() || reply.status < 200 || reply.status >= 300)
        throw ApiError("Upload failed: "
                       + (reply.networkError.isEmpty() ? QString("HTTP %1").arg(reply.status) : reply.networkError));
}
