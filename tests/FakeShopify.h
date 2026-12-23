#pragma once
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QTcpServer>
#include <QTcpSocket>
#include <functional>

// A local stand-in for one Shopify store.
class FakeShopify : public QTcpServer {
public:
    struct Request {
        QString operation;
        QJsonObject variables;
    };
    struct Raw {
        int status;
        QByteArray body;
    };
    using Handler = std::function<QJsonObject(const QJsonObject &)>;

    QMap<QString, Handler> on;     // operation name -> "data"
    QMap<QString, QList<Raw>> raw; // answers used up first
    QMap<QString, QByteArray> files;
    QList<Request> requests;
    QList<QByteArray> uploads, tokenRequests;
    QByteArray validToken = "good-token";

    FakeShopify() {
        listen(QHostAddress::LocalHost);
        connect(this, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *socket = nextPendingConnection())
                connect(socket, &QTcpSocket::readyRead, this, [this, socket] { read(socket); });
        });
        on["ShopInfo"] = [](auto &) {
            QJsonArray scopes;
            for (const char *s : {"write_products", "write_files", "read_metaobjects"})
                scopes << QJsonObject{{"handle", s}};
            return QJsonObject{{"shop", QJsonObject{{"name", "Fake"}, {"currencyCode", "USD"}}},
                               {"currentAppInstallation", QJsonObject{{"accessScopes", scopes}}}};
        };
        on["FindProduct"] = [](auto &) { return QJsonObject{{"productByIdentifier", QJsonValue()}}; };
        on["FindFiles"] = [](auto &) { return QJsonObject{{"files", page({})}}; };
        on["FindCollection"] = [](auto &) { return QJsonObject{{"collectionByIdentifier", QJsonValue()}}; };
        on["Definitions"] = [](auto &) { return QJsonObject{{"metafieldDefinitions", page({})}}; };
        on["OwnerMetafields"] = [](auto &) { return QJsonObject{{"node", QJsonObject{{"metafields", page({})}}}}; };
        on["ProductMedia"] = [](auto &) { return product("media", page({})); };
        on["ProductCollections"] = [](auto &) { return product("collections", page({})); };
        on["SetProduct"] = [this](const QJsonObject &v) {
            const QString handle = v["input"]["handle"].toString();
            return saved("gid://shopify/Product/new-" + handle);
        };
        on["SetMetafield"] = [](auto &) {
            return QJsonObject{{"metafieldsSet", QJsonObject{{"metafields", QJsonArray()}, {"userErrors", QJsonArray()}}}};
        };
    }

    QString url(const QString &path = {}) const { return QString("http://127.0.0.1:%1%2").arg(serverPort()).arg(path); }

    static QJsonObject page(const QJsonArray &nodes, bool more = false) {
        return {{"nodes", nodes}, {"pageInfo", QJsonObject{{"hasNextPage", more}, {"endCursor", more ? "next" : ""}}}};
    }
    static QJsonObject product(const QString &key, const QJsonValue &value) {
        return {{"product", QJsonObject{{key, value}}}};
    }
    static QJsonObject saved(const QJsonValue &id, const QJsonArray &errors = {}) {
        return {{"productSet", QJsonObject{{"product", id.isNull() ? QJsonValue() : QJsonObject{{"id", id}}},
                                           {"productSetOperation", QJsonValue()}, {"userErrors", errors}}}};
    }
    QList<QJsonObject> sent(const QString &operation) const {
        QList<QJsonObject> result;
        for (const Request &r : requests)
            if (r.operation == operation)
                result << r.variables;
        return result;
    }

private:
    QMap<QTcpSocket *, QByteArray> m_buffers;

    void read(QTcpSocket *socket) {
        QByteArray &buffer = m_buffers[socket];
        buffer += socket->readAll();
        const auto end = buffer.indexOf("\r\n\r\n");
        if (end < 0)
            return;
        QMap<QByteArray, QByteArray> headers;
        const QList<QByteArray> lines = buffer.left(end).split('\n');
        for (const QByteArray &line : lines.mid(1))
            headers[line.left(line.indexOf(':')).trimmed().toLower()] = line.mid(line.indexOf(':') + 1).trimmed();
        const auto length = headers["content-length"].toLongLong();
        if (buffer.size() < end + 4 + length)
            return;
        const QByteArray body = buffer.mid(end + 4, length);
        const QString path = QString::fromLatin1(lines[0].split(' ')[1]);
        buffer.clear();
        const Raw answer = respond(path, headers, body);
        socket->write("HTTP/1.1 " + QByteArray::number(answer.status) + " X\r\nContent-Length: "
                      + QByteArray::number(answer.body.size()) + "\r\n\r\n" + answer.body);
    }

    Raw respond(const QString &path, const QMap<QByteArray, QByteArray> &headers, const QByteArray &body) {
        if (path == "/admin/oauth/access_token") {
            tokenRequests << body;
            if (!body.contains("client_secret=right"))
                return {400, R"({"error":"invalid_client"})"};
            return {200, QJsonDocument(QJsonObject{{"access_token", QString(validToken)}, {"expires_in", 86399}}).toJson()};
        }
        if (path == "/upload") {
            uploads << body;
            return {201, {}};
        }
        if (files.contains(path))
            return {200, files[path]};
        if (path != "/admin/api/2026-10/graphql.json")
            return {404, {}};
        if (headers["x-shopify-access-token"] != validToken)
            return {401, R"({"errors":"[API] Invalid API key or access token"})"};

        const QJsonObject json = QJsonDocument::fromJson(body).object();
        const QString operation = json["query"].toString().simplified().split(' ')[1].section('(', 0, 0);
        const QJsonObject variables = json["variables"].toObject();
        requests.append({operation, variables});
        if (QFile dump(qEnvironmentVariable("REQUEST_LOG")); !dump.fileName().isEmpty() && dump.open(QIODevice::Append))
            dump.write(QJsonDocument(json).toJson(QJsonDocument::Compact) + '\n');
        if (!raw[operation].isEmpty())
            return raw[operation].takeFirst();
        if (!on.contains(operation))
            return {200, QJsonDocument(QJsonObject{{"errors", QJsonArray{QJsonObject{{"message", "no fake for " + operation}}}}}).toJson()};
        return {200, QJsonDocument(QJsonObject{{"data", on[operation](variables)}}).toJson()};
    }
};
