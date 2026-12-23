#pragma once
#include "ShopifyClient.h"

#include <QHash>
#include <QMap>
#include <optional>

enum class LogLevel { Info, Success, Warning, Error };

struct CopySummary {
    int created = 0, updated = 0, skipped = 0, failed = 0, notStarted = 0, warnings = 0;
};

struct SalesChannel {
    QString id, name;
};

struct CopyOptions {
    bool updateExisting = false; // otherwise products that already exist are skipped
    bool setActive = false;      // otherwise new products are drafts and existing ones keep their status
    QString stockLocationId;     // in the target store; when set, every variant of a new product gets stockQuantity
    int stockQuantity = 0;
    QList<SalesChannel> channels; // in the target store; copied and updated products are published to them
};

// Copies products from one store to another.
class ProductCopier {
public:
    ProductCopier(ShopifyClient &source, ShopifyClient &target, CopyOptions options);

    std::function<void(LogLevel, const QString &)> onLog;
    std::function<void(int done, const QString &step)> onProgress;

    CopySummary run(const QStringList &productIds);

    int mediaWaitMs = 60'000; // how long to wait for Shopify to finish processing files

private:
    enum class Outcome { Created, Updated, Skipped };

    struct File {
        QString contentType, url, name, mimeType, alt;
        qint64 size = 0;
    };
    struct Converted {
        QString value;
        QStringList missing; // links with no counterpart in the target store
    };
    // A metafield whose links could not be resolved yet, for example to a product later in this run.
    struct Deferred {
        QString ownerId, label, ns, key, type, value; // ownerId and value belong to the source store
    };

    Outcome copyProduct(const QString &sourceId);
    QJsonObject buildInput(const QJsonObject &product, const QString &existingId, const QString &label);
    QJsonArray buildOptions(const QJsonObject &product, const QString &label, QSet<QString> &linkedKeys);
    QJsonArray buildVariants(const QString &sourceId, const QString &existingId, const QJsonObject &product,
                             const QHash<QString, QJsonObject> &files, const QSet<QString> &linkedKeys, const QString &label);
    QJsonArray buildMetafields(const QString &ownerType, const QString &ownerId, const QJsonArray &source,
                               const QJsonArray &existing, const QSet<QString> &skip, const QString &label);
    QJsonArray buildCollections(const QString &sourceId, const QString &existingId, const QString &label);
    QString saveProduct(QJsonObject input, const QString &existingId, const QString &label);
    QJsonArray variantMetafields(ShopifyClient &client, const QJsonValue &variant);
    void finishDeferred();
    void publishSaved();
    void verifyMedia();
    void compareCurrencies();

    Converted convertValue(const QString &type, const QString &value);
    QString resolve(const QString &sourceId);
    QString findCounterpart(const QString &sourceId, QString &description);
    QString findVariant(const QString &handle, const QJsonArray &selectedOptions);
    QString copyFile(const File &file);
    QString findExistingFile(const File &file);
    QString sourceUrlFor(const File &file);
    static std::optional<File> readFile(const QJsonValue &node);

    bool prepareDefinition(const QString &ownerType, const QString &ns, const QString &key, const QString &type);
    QString createDefinition(const QString &ownerType, const QString &ns, const QString &key);
    QMap<QString, QString> loadDefinitions(ShopifyClient &client, const QString &ownerType);

    void log(LogLevel level, const QString &message);

    ShopifyClient &m_source;
    ShopifyClient &m_target;
    CopyOptions m_options;
    bool m_fileCheckFailed = false; // reported once per run
    CopySummary m_summary;

    QHash<QString, QString> m_resolved;    // source id -> target id, "" when there is none
    QHash<QString, QString> m_description; // source id -> text for the report
    QHash<QString, QString> m_filesByUrl;  // source url -> target file id
    QHash<QString, QMap<QString, QString>> m_sourceDefinitions, m_targetDefinitions; // owner -> "ns.key" -> type
    QHash<QString, bool> m_preparedDefinitions;
    QList<Deferred> m_deferred;
    QList<QPair<QString, QString>> m_saved; // target product id, title
    QList<QPair<QString, QString>> m_unpublished; // like m_saved, until they are in every chosen channel
};
