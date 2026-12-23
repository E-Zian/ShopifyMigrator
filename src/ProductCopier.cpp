#include "ProductCopier.h"
#include "Queries.h"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QTemporaryFile>
#include <QUrl>
#include <algorithm>

namespace {

constexpr int kAsyncVariantLimit = 100; // larger products are saved in the background to avoid timeouts
constexpr int kMaxDroppedRounds = 10;

QString userErrors(const QJsonValue &payload) {
    QStringList messages;
    for (const QJsonValue &error : payload["userErrors"].toArray())
        messages << error["message"].toString();
    messages.removeDuplicates();
    return messages.join("; ");
}

bool isReference(const QString &type) { return type.endsWith("_reference"); }

QString metafieldKey(const QJsonValue &m) { return m["namespace"].toString() + "." + m["key"].toString(); }

// Identifies a variant by its options, whatever order they are listed in.
QString optionKey(const QJsonArray &selectedOptions) {
    QStringList parts;
    for (const QJsonValue &o : selectedOptions)
        parts << o["name"].toString() + '\x1f' + o["value"].toString();
    parts.sort();
    return parts.join('\x1e');
}

QJsonObject metafieldInput(const QJsonValue &m, const QString &value) {
    return {{"namespace", m["namespace"]}, {"key", m["key"]}, {"type", m["type"]}, {"value", value}};
}

QString quoted(QString text) {
    text.replace('\\', "\\\\").replace('"', "\\\"");
    return '"' + text + '"';
}

} // namespace

ProductCopier::ProductCopier(ShopifyClient &source, ShopifyClient &target, CopyOptions options)
    : m_source(source), m_target(target), m_options(std::move(options)) {
    m_source.onWarning = m_target.onWarning = [this](const QString &text) { log(LogLevel::Warning, text); };
}

void ProductCopier::log(LogLevel level, const QString &message) {
    if (level == LogLevel::Warning)
        ++m_summary.warnings;
    if (onLog)
        onLog(level, message);
}

CopySummary ProductCopier::run(const QStringList &productIds) {
    m_summary = {};
    int done = 0;
    const auto step = [&](const QString &text) {
        if (onProgress)
            onProgress(done, text);
    };
    try {
        step("Connecting…");
        compareCurrencies();
        for (; done < productIds.size(); ++done) {
            m_source.checkCancelled();
            step(QString("Copying product %1 of %2…").arg(done + 1).arg(productIds.size()));
            try {
                switch (copyProduct(productIds[done])) {
                case Outcome::Created: ++m_summary.created; break;
                case Outcome::Updated: ++m_summary.updated; break;
                case Outcome::Skipped: ++m_summary.skipped; break;
                }
            } catch (const ApiError &e) {
                if (e.fatal)
                    throw;
                ++m_summary.failed;
                log(LogLevel::Error, "Not copied: " + e.text());
            }
        }
        step("Linking related items…");
        finishDeferred();
        if (!m_unpublished.isEmpty())
            step("Publishing to sales channels…");
        publishSaved();
        step("Waiting for Shopify to process the images…");
        verifyMedia();
    } catch (const Cancelled &) {
        log(LogLevel::Warning, "Stopped before everything was finished.");
    } catch (const ApiError &e) {
        log(LogLevel::Error, e.text());
    }
    for (const Deferred &d : std::as_const(m_deferred))
        log(LogLevel::Warning, d.label + ": metafield " + d.ns + "." + d.key + " was not linked because the copy stopped early.");
    m_deferred.clear();
    for (const auto &[id, title] : std::as_const(m_unpublished))
        log(LogLevel::Warning, title + ": was not published to its sales channels because the copy stopped early.");
    m_unpublished.clear();
    m_summary.notStarted = int(productIds.size()) - m_summary.created - m_summary.updated - m_summary.skipped - m_summary.failed;
    return m_summary;
}

void ProductCopier::compareCurrencies() {
    const QString from = at(m_source.run(kShopInfo), "shop.currencyCode").toString();
    const QString to = at(m_target.run(kShopInfo), "shop.currencyCode").toString();
    if (from != to)
        log(LogLevel::Warning, QString("The stores use different currencies (%1 and %2). Prices are copied as plain numbers, "
                                       "not converted.").arg(from, to));
}

ProductCopier::Outcome ProductCopier::copyProduct(const QString &sourceId) {
    const QJsonObject product = m_source.run(kProduct, {{"id", sourceId}})["product"].toObject();
    if (product.isEmpty())
        throw ApiError("a selected product no longer exists in " + m_source.store().name + ".");
    const QString title = product["title"].toString();
    const QString handle = product["handle"].toString();

    const QString existingId = at(m_target.run(kFindProduct, {{"handle", handle}}), "productByIdentifier.id").toString();
    if (!existingId.isEmpty() && !m_options.updateExisting) {
        m_resolved[sourceId] = existingId;
        log(LogLevel::Info, title + ": skipped, already in " + m_target.store().name + ".");
        return Outcome::Skipped;
    }

    const auto deferredBefore = m_deferred.size();
    QString targetId;
    try {
        targetId = saveProduct(buildInput(product, existingId, title), existingId, title);
    } catch (const ApiError &e) {
        m_deferred.resize(deferredBefore);
        throw ApiError(title + ": " + e.text(), e.fatal);
    }
    m_resolved[sourceId] = targetId;
    m_saved.append({targetId, title});
    if (!m_options.channels.isEmpty())
        m_unpublished.append({targetId, title});

    if (product["descriptionHtml"].toString().contains("cdn.shopify.com"))
        log(LogLevel::Warning, title + ": the description shows images hosted by " + m_source.store().name
                                   + ". They will break if they are deleted there.");
    if (product["requiresSellingPlan"].toBool())
        log(LogLevel::Warning, title + ": is sold only by subscription. Selling plans are not copied.");
    if (!product["combinedListingRole"].isNull())
        log(LogLevel::Warning, title + ": is part of a combined listing. That grouping is not copied.");
    if (!m_options.stockLocationId.isEmpty() && !existingId.isEmpty())
        log(LogLevel::Info, title + ": stock was not changed, because the product already existed.");
    log(LogLevel::Success, title + (existingId.isEmpty() ? m_options.setActive ? ": copied and set as active." : ": copied as a draft."
                                                        : m_options.setActive ? ": updated and set as active." : ": updated."));
    return existingId.isEmpty() ? Outcome::Created : Outcome::Updated;
}

QJsonObject ProductCopier::buildInput(const QJsonObject &product, const QString &existingId, const QString &label) {
    const QString sourceId = product["id"].toString();
    QJsonObject input;
    for (const char *key : {"title", "handle", "descriptionHtml", "vendor", "productType", "tags", "templateSuffix"})
        input[key] = product[key];
    input["seo"] = QJsonObject{{"title", at(product, "seo.title")}, {"description", at(product, "seo.description")}};
    // Category ids are the same in every store.
    input["category"] = product["category"].isObject() ? at(product, "category.id") : QJsonValue();
    if (product["isGiftCard"].toBool()) {
        input["giftCardTemplateSuffix"] = product["giftCardTemplateSuffix"];
        if (existingId.isEmpty())
            input["giftCard"] = true;
    }
    if (m_options.setActive)
        input["status"] = "ACTIVE";
    else if (existingId.isEmpty())
        input["status"] = "DRAFT"; // an update leaves the live status alone

    QHash<QString, QJsonObject> files; // source media id -> file input
    QJsonArray fileList;
    for (const QJsonValue &node : m_source.runAll(kProductMedia, {{"id", sourceId}}, "product.media")) {
        const std::optional<File> file = readFile(node);
        if (!file) {
            log(LogLevel::Warning, label + ": one image or video was skipped because it is not ready in "
                                       + m_source.store().name + ".");
            continue;
        }
        QJsonObject entry{{"alt", file->alt}};
        try {
            // Reusing an identical file keeps repeated updates from filling the store with duplicates.
            if (const QString known = findExistingFile(*file); !known.isEmpty()) {
                entry["id"] = known;
            } else {
                entry["originalSource"] = sourceUrlFor(*file);
                entry["contentType"] = file->contentType;
                if (file->contentType != "EXTERNAL_VIDEO")
                    entry["filename"] = file->name;
            }
        } catch (const ApiError &e) {
            // On an update, leaving the file out would remove it from the live product.
            if (e.fatal || !existingId.isEmpty())
                throw;
            log(LogLevel::Warning, label + ": " + file->name + " was not copied. " + e.text());
            continue;
        }
        files[node["id"].toString()] = entry;
        fileList << entry;
    }
    input["files"] = fileList;

    QSet<QString> linkedKeys;
    input["productOptions"] = buildOptions(product, label, linkedKeys);
    input["variants"] = buildVariants(sourceId, existingId, input, files, linkedKeys, label);
    input["collections"] = buildCollections(sourceId, existingId, label);

    const QJsonArray metafields = m_source.runAll(kOwnerMetafields, {{"id", sourceId}}, "node.metafields");
    const QJsonArray existing = existingId.isEmpty()
        ? QJsonArray() : m_target.runAll(kOwnerMetafields, {{"id", existingId}}, "node.metafields");
    input["metafields"] = buildMetafields("PRODUCT", sourceId, metafields, existing, linkedKeys, label);
    return input;
}

QJsonArray ProductCopier::buildOptions(const QJsonObject &product, const QString &label, QSet<QString> &linkedKeys) {
    QJsonArray result;
    for (const QJsonValue &option : product["options"].toArray()) {
        const QString name = option["name"].toString();
        const QJsonArray values = option["optionValues"].toArray();
        QJsonObject entry{{"name", name}, {"position", option["position"]}};

        const QJsonValue linked = option["linkedMetafield"];
        if (linked.isObject()) {
            QJsonArray targets;
            for (const QJsonValue &value : values) {
                const QString id = value["linkedMetafieldValue"].toString();
                const QString target = id.startsWith("gid://") ? resolve(id) : id;
                if (!target.isEmpty())
                    targets << target;
            }
            const bool ready = prepareDefinition("PRODUCT", linked["namespace"].toString(), linked["key"].toString(), {});
            if (ready && targets.size() == values.size()) {
                entry["linkedMetafield"] = QJsonObject{
                    {"namespace", linked["namespace"]}, {"key", linked["key"]}, {"values", targets}};
                linkedKeys << metafieldKey(linked); // the option itself fills in this metafield
                result << entry;
                continue;
            }
            log(LogLevel::Warning, label + ": option " + name + " was copied as plain text, because its linked entries do not all exist in "
                                       + m_target.store().name + ".");
        }
        QJsonArray names;
        for (const QJsonValue &value : values)
            names << QJsonObject{{"name", value["name"]}};
        entry["values"] = names;
        result << entry;
    }
    return result;
}

QJsonArray ProductCopier::variantMetafields(ShopifyClient &client, const QJsonValue &variant) {
    if (at(variant, "metafields.pageInfo.hasNextPage").toBool())
        return client.runAll(kOwnerMetafields, {{"id", variant["id"]}}, "node.metafields");
    if (!variant["metafields"].isObject())
        throw ApiError("the variant metafields could not be read from " + client.store().name + ".");
    return at(variant, "metafields.nodes").toArray();
}

QJsonArray ProductCopier::buildVariants(const QString &sourceId, const QString &existingId, const QJsonObject &input,
                                        const QHash<QString, QJsonObject> &files, const QSet<QString> &linkedKeys,
                                        const QString &label) {
    // Without their ids, Shopify could recreate the live variants and lose their stock and order history.
    QHash<QString, QJsonObject> existing;
    if (!existingId.isEmpty())
        for (const QJsonValue &v : m_target.runAll(kProductVariants, {{"id", existingId}}, "product.variants"))
            existing[optionKey(v["selectedOptions"].toArray())] = v.toObject();

    QSet<QString> linkedOptions;
    for (const QJsonValue &option : input["productOptions"].toArray())
        if (option["linkedMetafield"].isObject())
            linkedOptions << option["name"].toString();

    QJsonArray result;
    for (const QJsonValue &v : m_source.runAll(kProductVariants, {{"id", sourceId}}, "product.variants")) {
        const QString variantLabel = label + " / " + v["title"].toString();
        const QJsonObject match = existing.value(optionKey(v["selectedOptions"].toArray()));
        QJsonObject out;
        if (!match.isEmpty())
            out["id"] = match["id"];

        QJsonArray optionValues;
        for (const QJsonValue &o : v["selectedOptions"].toArray()) {
            QJsonObject value{{"optionName", o["name"]}};
            if (linkedOptions.contains(o["name"].toString())) {
                const QString id = at(o, "optionValue.linkedMetafieldValue").toString();
                value["linkedMetafieldValue"] = id.startsWith("gid://") ? resolve(id) : id;
            } else {
                value["name"] = o["value"];
            }
            optionValues << value;
        }
        out["optionValues"] = optionValues;

        for (const char *key : {"position", "price", "compareAtPrice", "inventoryPolicy", "taxable", "showUnitPrice"})
            out[key] = v[QLatin1String(key)];
        out["sku"] = v["sku"].toString();
        if (!v["taxCode"].toString().isEmpty())
            out["taxCode"] = v["taxCode"];
        QJsonArray barcodes;
        for (const QJsonValue &b : at(v, "barcodes.nodes").toArray()) {
            QJsonObject barcode{{"value", b["value"]}};
            if (!b["type"].isNull())
                barcode["type"] = b["type"];
            barcodes << barcode;
        }
        out["barcodes"] = barcodes;
        if (v["unitPriceMeasurement"].isObject())
            out["unitPriceMeasurement"] = v["unitPriceMeasurement"];

        const QString mediaId = at(v, "media.nodes").toArray().first()["id"].toString();
        if (files.contains(mediaId))
            out["file"] = files[mediaId];

        const QJsonValue item = v["inventoryItem"];
        QJsonObject inventory{{"tracked", item["tracked"]}, {"requiresShipping", item["requiresShipping"]}};
        for (const char *key : {"harmonizedSystemCode", "countryCodeOfOrigin", "provinceCodeOfOrigin"})
            if (!item[QLatin1String(key)].toString().isEmpty())
                inventory[key] = item[QLatin1String(key)];
        if (item["unitCost"].isObject())
            inventory["cost"] = at(item, "unitCost.amount");
        if (at(item, "measurement.weight").isObject())
            inventory["measurement"] = QJsonObject{{"weight", at(item, "measurement.weight")}};
        if (const QJsonArray codes = at(item, "countryHarmonizedSystemCodes.nodes").toArray(); !codes.isEmpty())
            inventory["countryHarmonizedSystemCodes"] = codes;
        if (at(item, "countryHarmonizedSystemCodes.pageInfo.hasNextPage").toBool())
            log(LogLevel::Warning, variantLabel + ": only the first 10 country customs codes were copied.");
        out["inventoryItem"] = inventory;
        // Only for new products: an update must never overwrite live stock.
        if (!m_options.stockLocationId.isEmpty() && existingId.isEmpty()) {
            if (item["tracked"].toBool())
                out["inventoryQuantities"] = QJsonArray{QJsonObject{
                    {"locationId", m_options.stockLocationId}, {"name", "available"}, {"quantity", m_options.stockQuantity}}};
            else
                log(LogLevel::Info, variantLabel + ": no stock was set, because it does not track quantity.");
        }

        out["metafields"] = buildMetafields("PRODUCTVARIANT", v["id"].toString(), variantMetafields(m_source, v),
                                            match.isEmpty() ? QJsonArray() : variantMetafields(m_target, match),
                                            linkedKeys, variantLabel);
        if (v["requiresComponents"].toBool())
            log(LogLevel::Warning, variantLabel + ": is a bundle. The items inside it are not copied.");
        result << out;
    }
    return result;
}

QJsonArray ProductCopier::buildCollections(const QString &sourceId, const QString &existingId, const QString &label) {
    QStringList ids;
    // Keep the collections the live product is already in. Rule-based ones fill themselves.
    if (!existingId.isEmpty())
        for (const QJsonValue &c : m_target.runAll(kProductCollections, {{"id", existingId}}, "product.collections"))
            if (!c["ruleSet"].isObject())
                ids << c["id"].toString();
    for (const QJsonValue &c : m_source.runAll(kProductCollections, {{"id", sourceId}}, "product.collections")) {
        const QJsonValue found = m_target.run(kFindCollection, {{"handle", c["handle"]}})["collectionByIdentifier"];
        if (!found.isObject())
            log(LogLevel::Warning, label + ": collection \"" + c["title"].toString() + "\" does not exist in "
                                       + m_target.store().name + ".");
        else if (!found["ruleSet"].isObject())
            ids << found["id"].toString();
    }
    ids.removeDuplicates();
    return QJsonArray::fromStringList(ids);
}

QJsonArray ProductCopier::buildMetafields(const QString &ownerType, const QString &ownerId, const QJsonArray &source,
                                          const QJsonArray &existing, const QSet<QString> &skip, const QString &label) {
    QJsonArray result;
    QSet<QString> written = skip;
    for (const QJsonValue &m : source) {
        const QString name = metafieldKey(m), type = m["type"].toString(), value = m["value"].toString();
        if (skip.contains(name))
            continue;
        if (name.startsWith("app--")) {
            log(LogLevel::Warning, label + ": metafield " + name + " belongs to another app and was not copied.");
            continue;
        }
        if (!prepareDefinition(ownerType, m["namespace"].toString(), m["key"].toString(), type)) {
            log(LogLevel::Warning, label + ": metafield " + name + " was not copied, because "
                                       + m_target.store().name + " defines it with a different type.");
            continue;
        }
        const Converted converted = convertValue(type, value);
        if (!converted.missing.isEmpty()) {
            m_deferred.append({ownerId, label, m["namespace"].toString(), m["key"].toString(), type, value});
            continue;
        }
        result << metafieldInput(m, converted.value);
        written << name;
    }
    // Shopify deletes whatever is left out, so send back what only the target has (review scores, for example).
    for (const QJsonValue &m : existing)
        if (!written.contains(metafieldKey(m)))
            result << metafieldInput(m, m["value"].toString());
    return result;
}

QString ProductCopier::saveProduct(QJsonObject input, const QString &existingId, const QString &label) {
    for (int round = 0; round < kMaxDroppedRounds; ++round) {
        const bool synchronous = input["variants"].toArray().size() <= kAsyncVariantLimit;
        QJsonObject variables{{"input", input}, {"synchronous", synchronous}};
        if (!existingId.isEmpty())
            variables["identifier"] = QJsonObject{{"id", existingId}};
        QJsonValue payload = m_target.run(kSetProduct, variables)["productSet"];
        if (payload["userErrors"].toArray().isEmpty() && !synchronous) {
            const QJsonValue operation = at(payload, "productSetOperation.id");
            if (!operation.isString())
                throw ApiError("Shopify did not start saving the product.");
            do {
                m_target.pause(1000);
                payload = m_target.run(kSetProductStatus, {{"id", operation}})["productOperation"];
            } while (payload.isObject() && payload["status"].toString() != "COMPLETE");
        }

        const QJsonArray errors = payload["userErrors"].toArray();
        const QString id = at(payload, "product.id").toString();
        if (errors.isEmpty()) {
            if (id.isEmpty())
                throw ApiError("Shopify did not confirm that the product was saved.");
            return id;
        }

        // One bad metafield rejects the whole product. Leave out just the rejected ones and try again.
        QMap<int, QMap<int, QString>> rejected; // variant index (-1 for the product) -> metafield index -> reason
        for (const QJsonValue &error : errors) {
            QStringList path;
            for (const QJsonValue &part : error["field"].toArray())
                path << part.toVariant().toString();
            const auto m = path.indexOf("metafields"), v = path.indexOf("variants");
            bool okM = false, okV = true;
            const int metafield = m >= 0 ? path.value(m + 1).toInt(&okM) : -1;
            const int variant = v >= 0 ? path.value(v + 1).toInt(&okV) : -1;
            // On an update, dropping a metafield would delete the live value, so fail instead.
            if (!okM || !okV || !existingId.isEmpty())
                throw ApiError(userErrors(payload));
            rejected[variant][metafield] = error["message"].toString();
        }
        QJsonArray variants = input["variants"].toArray();
        for (auto owner = rejected.cbegin(); owner != rejected.cend(); ++owner) {
            QJsonObject holder = owner.key() < 0 ? input : variants.at(owner.key()).toObject();
            QJsonArray metafields = holder["metafields"].toArray();
            const QList<int> indexes = owner->keys();
            for (auto i = indexes.crbegin(); i != indexes.crend(); ++i) {
                if (*i < 0 || *i >= metafields.size())
                    throw ApiError(userErrors(payload));
                log(LogLevel::Warning, label + ": metafield " + metafieldKey(metafields.at(*i)) + " was not copied. "
                                           + owner->value(*i));
                metafields.removeAt(*i);
            }
            holder["metafields"] = metafields;
            if (owner.key() < 0)
                input = holder;
            else
                variants[owner.key()] = holder;
        }
        input["variants"] = variants;
    }
    throw ApiError("Shopify kept rejecting its metafields.");
}

void ProductCopier::finishDeferred() {
    // Products copied later in this run exist now, so look again for everything that was missing.
    m_resolved.removeIf([](auto entry) { return entry.value().isEmpty(); });
    while (!m_deferred.isEmpty()) {
        const Deferred d = m_deferred.first();
        const QString name = d.ns + "." + d.key;
        try {
            const Converted converted = convertValue(d.type, d.value);
            if (!converted.missing.isEmpty())
                log(LogLevel::Warning, d.label + ": metafield " + name + " links to items that are not in "
                                           + m_target.store().name + ": " + converted.missing.join(", ") + ".");
            const QString owner = resolve(d.ownerId);
            if (!converted.value.isEmpty() && !owner.isEmpty()) {
                const QJsonObject input{{"ownerId", owner}, {"namespace", d.ns}, {"key", d.key},
                                        {"type", d.type}, {"value", converted.value}};
                const QJsonValue payload = m_target.run(kSetMetafield, {{"metafields", QJsonArray{input}}})["metafieldsSet"];
                if (const QString error = userErrors(payload); !error.isEmpty())
                    throw ApiError(error);
            } else if (owner.isEmpty()) {
                throw ApiError("its product or variant was not found in the target store.");
            }
        } catch (const ApiError &e) {
            if (e.fatal)
                throw;
            log(LogLevel::Warning, d.label + ": metafield " + name + " was not copied. " + e.text());
        }
        m_deferred.removeFirst();
    }
}

// Shopify leaves products made through its API out of every sales channel.
void ProductCopier::publishSaved() {
    while (!m_unpublished.isEmpty()) {
        const auto [id, title] = m_unpublished.first();
        QStringList published;
        // One channel at a time, so that a channel that refuses does not block the others.
        for (const SalesChannel &channel : std::as_const(m_options.channels)) {
            try {
                const QJsonObject input{{"publicationId", channel.id}};
                const QJsonValue payload = m_target.run(kPublish, {{"id", id}, {"input", QJsonArray{input}}})["publishablePublish"];
                if (const QString error = userErrors(payload); !error.isEmpty())
                    throw ApiError(error);
                published << channel.name;
            } catch (const ApiError &e) {
                if (e.fatal)
                    throw;
                log(LogLevel::Warning, title + ": was not published to " + channel.name + ". " + e.text());
            }
        }
        if (!published.isEmpty())
            log(LogLevel::Info, title + ": published to " + published.join(", ") + ".");
        m_unpublished.removeFirst();
    }
}

void ProductCopier::verifyMedia() {
    QElapsedTimer timer;
    timer.start();
    QList<QPair<QString, QString>> waiting = m_saved;
    m_saved.clear();
    while (!waiting.isEmpty()) {
        QList<QPair<QString, QString>> next;
        for (const auto &[id, title] : std::as_const(waiting)) {
            QStringList failures;
            bool processing = false;
            for (const QJsonValue &media : m_target.runAll(kProductMedia, {{"id", id}}, "product.media")) {
                const QString status = media["status"].toString();
                processing |= status == "UPLOADED" || status == "PROCESSING";
                if (status == "FAILED") {
                    const QString reason = media["mediaErrors"].toArray().first()["message"].toString();
                    failures << (reason.isEmpty() ? "Shopify could not process a file" : reason);
                }
            }
            if (processing)
                next.append({id, title});
            else
                for (const QString &failure : std::as_const(failures))
                    log(LogLevel::Warning, title + ": an image or video failed. " + failure);
        }
        waiting = next;
        if (waiting.isEmpty())
            return;
        if (timer.elapsed() > mediaWaitMs) {
            for (const auto &[id, title] : std::as_const(waiting))
                log(LogLevel::Warning, title + ": Shopify is still processing some images or videos. Check them later.");
            return;
        }
        m_target.pause(2000);
    }
}

ProductCopier::Converted ProductCopier::convertValue(const QString &type, const QString &value) {
    if (!isReference(type))
        return {value, {}};
    if (!type.startsWith("list.")) {
        const QString id = resolve(value);
        return {id, id.isEmpty() ? QStringList{m_description.value(value, value)} : QStringList{}};
    }
    QJsonArray ids;
    QStringList missing;
    for (const QJsonValue &entry : QJsonDocument::fromJson(value.toUtf8()).array()) {
        const QString id = resolve(entry.toString());
        if (id.isEmpty())
            missing << m_description.value(entry.toString(), entry.toString());
        else
            ids << id;
    }
    if (ids.isEmpty() && !missing.isEmpty())
        return {{}, missing};
    return {QString::fromUtf8(QJsonDocument(ids).toJson(QJsonDocument::Compact)), missing};
}

QString ProductCopier::resolve(const QString &sourceId) {
    if (sourceId.startsWith("gid://shopify/Taxonomy"))
        return sourceId; // the same in every store
    if (const auto known = m_resolved.constFind(sourceId); known != m_resolved.constEnd())
        return *known;
    QString description = sourceId, target;
    try {
        target = findCounterpart(sourceId, description);
    } catch (const ApiError &e) {
        if (e.fatal)
            throw;
        description += " (" + e.text() + ")";
    }
    m_description[sourceId] = description;
    return m_resolved[sourceId] = target;
}

QString ProductCopier::findCounterpart(const QString &sourceId, QString &description) {
    const QJsonValue node = m_source.run(kReference, {{"id", sourceId}})["node"];
    const QString kind = node["__typename"].toString(), handle = node["handle"].toString();
    if (kind.isEmpty()) {
        description = "an item deleted from " + m_source.store().name;
        return {};
    }
    description = kind.toLower() + " \"" + handle + "\"";
    if (kind == "Product")
        return at(m_target.run(kFindProduct, {{"handle", handle}}), "productByIdentifier.id").toString();
    if (kind == "ProductVariant") {
        const QString product = at(node, "product.handle").toString();
        description = "a variant of \"" + product + "\"";
        return findVariant(product, node["selectedOptions"].toArray());
    }
    if (kind == "Collection")
        return at(m_target.run(kFindCollection, {{"handle", handle}}), "collectionByIdentifier.id").toString();
    if (kind == "Metaobject") {
        description = "metaobject \"" + handle + "\" (" + node["type"].toString() + ")";
        return at(m_target.run(kFindMetaobject, {{"type", node["type"]}, {"handle", handle}}), "metaobjectByHandle.id").toString();
    }
    if (kind == "MetaobjectDefinition") {
        description = "metaobject definition \"" + node["type"].toString() + "\"";
        return at(m_target.run(kFindMetaobjectDefinition, {{"type", node["type"]}}), "metaobjectDefinitionByType.id").toString();
    }
    if (kind == "Page") {
        for (const QJsonValue &page : at(m_target.run(kFindPages, {{"query", "handle:" + quoted(handle)}}), "pages.nodes").toArray())
            if (page["handle"].toString() == handle)
                return page["id"].toString();
        return {};
    }
    if (kind == "Article") {
        const QJsonValue blog = at(node, "blog.handle");
        for (const QJsonValue &a : at(m_target.run(kFindArticles, {{"query", "handle:" + quoted(handle)}}), "articles.nodes").toArray())
            if (a["handle"].toString() == handle && at(a, "blog.handle") == blog)
                return a["id"].toString();
        return {};
    }
    if (const std::optional<File> file = readFile(node)) {
        description = "file \"" + file->name + "\"";
        return copyFile(*file);
    }
    description = "a " + kind.toLower() + ", which cannot be matched between stores";
    return {};
}

QString ProductCopier::findVariant(const QString &handle, const QJsonArray &selectedOptions) {
    const QJsonValue product = m_target.run(kFindProduct, {{"handle", handle}})["productByIdentifier"];
    if (!product.isObject())
        return {};
    const QString wanted = optionKey(selectedOptions);
    for (const QJsonValue &v : m_target.runAll(kFindVariants, {{"handle", handle}}, "productByIdentifier.variants"))
        if (optionKey(v["selectedOptions"].toArray()) == wanted)
            return v["id"].toString();
    return {};
}

std::optional<ProductCopier::File> ProductCopier::readFile(const QJsonValue &node) {
    const QString kind = node["__typename"].toString();
    File file;
    file.alt = node["alt"].toString();
    if (kind == "MediaImage") {
        file.contentType = "IMAGE";
        file.url = at(node, "image.url").toString();
        file.size = at(node, "imageSource.fileSize").toInteger();
    } else if (kind == "GenericFile") {
        file.contentType = "FILE";
        file.url = node["url"].toString();
        file.mimeType = node["mimeType"].toString();
        file.size = node["originalFileSize"].toInteger();
    } else if (kind == "ExternalVideo") {
        file.contentType = "EXTERNAL_VIDEO";
        file.url = node["originUrl"].toString();
    } else if (kind == "Video" || kind == "Model3d") {
        const QJsonValue source = node[kind == "Video" ? QLatin1String("videoSource") : QLatin1String("modelSource")];
        file.contentType = kind == "Video" ? "VIDEO" : "MODEL_3D";
        file.url = source["url"].toString();
        file.mimeType = source["mimeType"].toString();
        file.size = source["fileSize"].toInteger();
        file.name = node["filename"].toString();
    }
    if (file.name.isEmpty())
        file.name = QUrl(file.url).fileName();
    return file.url.isEmpty() ? std::nullopt : std::optional(file);
}

QString ProductCopier::findExistingFile(const File &file) {
    if (const QString known = m_filesByUrl.value(file.url); !known.isEmpty())
        return known;
    if (file.contentType == "EXTERNAL_VIDEO" || file.size <= 0)
        return {};
    // Same name and same size: treat it as the same file.
    QJsonObject data;
    try {
        data = m_target.run(kFindFiles, {{"query", "filename:" + quoted(file.name)}});
    } catch (const ApiError &e) {
        if (e.fatal)
            throw;
        // This check only avoids duplicates, so failing it must not cost the product its images.
        if (!m_fileCheckFailed)
            log(LogLevel::Warning, "Could not check which files " + m_target.store().name
                                       + " already has, so they are uploaded again. " + e.text());
        m_fileCheckFailed = true;
        return {};
    }
    for (const QJsonValue &node : at(data, "files.nodes").toArray()) {
        const std::optional<File> other = readFile(node);
        if (other && node["fileStatus"].toString() == "READY" && other->contentType == file.contentType
            && other->name == file.name && other->size == file.size)
            return m_filesByUrl[file.url] = node["id"].toString();
    }
    return {};
}

QString ProductCopier::sourceUrlFor(const File &file) {
    if (file.contentType != "VIDEO" && file.contentType != "MODEL_3D")
        return file.url; // Shopify fetches these itself
    QTemporaryFile local;
    if (!local.open())
        throw ApiError("No temporary file could be created: " + local.errorString());
    m_source.download(file.url, &local);
    const QJsonObject input{{"resource", file.contentType}, {"filename", file.name}, {"mimeType", file.mimeType},
                            {"httpMethod", "POST"}, {"fileSize", QString::number(local.size())}};
    const QJsonValue payload = m_target.run(kStagedUpload, {{"input", QJsonArray{input}}})["stagedUploadsCreate"];
    if (const QString error = userErrors(payload); !error.isEmpty())
        throw ApiError(error);
    const QJsonObject target = payload["stagedTargets"].toArray().first().toObject();
    m_target.upload(target, file.name, file.mimeType, &local);
    return target["resourceUrl"].toString();
}

QString ProductCopier::copyFile(const File &file) {
    if (const QString known = findExistingFile(file); !known.isEmpty())
        return known;
    QJsonObject input{{"originalSource", sourceUrlFor(file)}, {"contentType", file.contentType}, {"alt", file.alt}};
    if (file.contentType != "EXTERNAL_VIDEO")
        input["filename"] = file.name;
    const QJsonValue payload = m_target.run(kCreateFile, {{"files", QJsonArray{input}}})["fileCreate"];
    if (const QString error = userErrors(payload); !error.isEmpty())
        throw ApiError(error);
    const QString id = payload["files"].toArray().first()["id"].toString();
    // A metafield can only point at a file once Shopify has finished processing it.
    QElapsedTimer timer;
    timer.start();
    for (;;) {
        const QJsonValue node = m_target.run(kFileStatus, {{"id", id}})["node"];
        const QString status = node["fileStatus"].toString();
        if (status == "READY")
            return m_filesByUrl[file.url] = id;
        if (status == "FAILED")
            throw ApiError("Shopify could not process it: " + node["fileErrors"].toArray().first()["message"].toString());
        if (timer.elapsed() > mediaWaitMs)
            throw ApiError("Shopify is still processing it");
        m_target.pause(1000);
    }
}

QMap<QString, QString> ProductCopier::loadDefinitions(ShopifyClient &client, const QString &ownerType) {
    QMap<QString, QString> result;
    for (const QJsonValue &d : client.runAll(kDefinitions, {{"owner", ownerType}}, "metafieldDefinitions"))
        result[metafieldKey(d)] = at(d, "type.name").toString();
    return result;
}

// Returns false when the target store already uses this metafield name for another type.
bool ProductCopier::prepareDefinition(const QString &ownerType, const QString &ns, const QString &key, const QString &type) {
    const QString name = ns + "." + key;
    if (!m_targetDefinitions.contains(ownerType)) {
        m_sourceDefinitions[ownerType] = loadDefinitions(m_source, ownerType);
        m_targetDefinitions[ownerType] = loadDefinitions(m_target, ownerType);
    }
    if (const QString existing = m_targetDefinitions[ownerType].value(name); !existing.isEmpty())
        return type.isEmpty() || existing == type;
    const QString cacheKey = ownerType + "/" + name;
    if (!m_sourceDefinitions[ownerType].contains(name) || m_preparedDefinitions.contains(cacheKey))
        return true; // a metafield also works without a definition
    m_preparedDefinitions[cacheKey] = true;
    QString error;
    try {
        error = createDefinition(ownerType, ns, key);
    } catch (const ApiError &e) {
        if (e.fatal)
            throw;
        error = e.text();
    }
    if (error.isEmpty()) {
        m_targetDefinitions[ownerType][name] = m_sourceDefinitions[ownerType][name];
        log(LogLevel::Info, "Created the metafield definition " + name + " in " + m_target.store().name + ".");
    } else {
        log(LogLevel::Warning, "The metafield definition " + name + " could not be created: " + error);
    }
    return true;
}

QString ProductCopier::createDefinition(const QString &ownerType, const QString &ns, const QString &key) {
    const QJsonValue d = at(m_source.run(kDefinition, {{"owner", ownerType}, {"namespace", ns}, {"key", key}}),
                            "metafieldDefinitions.nodes").toArray().first();
    if (d["standardTemplate"].isObject())
        return userErrors(m_target.run(kEnableStandardDefinition, {{"owner", ownerType},
                                                                   {"namespace", at(d, "standardTemplate.namespace")},
                                                                   {"key", at(d, "standardTemplate.key")}})
                              ["standardMetafieldDefinitionEnable"]);

    QJsonObject input{{"ownerType", ownerType}, {"namespace", ns}, {"key", key}, {"name", d["name"]},
                      {"description", d["description"]}, {"type", at(d, "type.name")}, {"pin", !d["pinnedPosition"].isNull()}};
    QJsonArray validations;
    for (const QJsonValue &v : d["validations"].toArray()) {
        if (v["value"].isNull())
            continue;
        QString value = v["value"].toString();
        static const QRegularExpression link("gid://shopify/MetaobjectDefinition/\\d+");
        QStringList links;
        for (auto it = link.globalMatch(value); it.hasNext();)
            links << it.next().captured();
        links.removeDuplicates();
        // Longest first, so that id 12 never replaces the start of id 123.
        std::sort(links.begin(), links.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
        QStringList targets;
        for (qsizetype i = 0; i < links.size(); ++i) {
            const QString target = resolve(links[i]);
            if (target.isEmpty())
                return "it needs " + m_description.value(links[i]) + ", which is not in the target store.";
            targets << target;
            value.replace(links[i], QString("\x01%1\x01").arg(i));
        }
        for (qsizetype i = 0; i < targets.size(); ++i)
            value.replace(QString("\x01%1\x01").arg(i), targets[i]);
        validations << QJsonObject{{"name", v["name"]}, {"value", value}};
    }
    input["validations"] = validations;

    QJsonObject access;
    if (at(d, "access.storefront").isString())
        access["storefront"] = at(d, "access.storefront");
    if (at(d, "access.customerAccount").toString() != "NONE")
        access["customerAccount"] = at(d, "access.customerAccount");
    input["access"] = access;

    QJsonObject capabilities;
    const QJsonObject available = d["capabilities"].toObject();
    for (auto it = available.begin(); it != available.end(); ++it)
        if (at(it.value(), "enabled").toBool())
            capabilities[it.key()] = QJsonObject{{"enabled", true}};
    input["capabilities"] = capabilities;

    if (at(d, "constraints.key").isString()) {
        QJsonArray values;
        for (const QJsonValue &v : at(d, "constraints.values.nodes").toArray())
            values << v["value"];
        input["constraints"] = QJsonObject{{"key", at(d, "constraints.key")}, {"values", values}};
        if (at(d, "constraints.values.pageInfo.hasNextPage").toBool())
            log(LogLevel::Warning, "The metafield definition " + ns + "." + key + " applies to more than 250 categories. Only the first 250 were copied.");
    }

    QString error = userErrors(m_target.run(kCreateDefinition, {{"definition", input}})["metafieldDefinitionCreate"]);
    if (!error.isEmpty() && input["pin"].toBool()) { // each store has a limit on pinned definitions
        input["pin"] = false;
        error = userErrors(m_target.run(kCreateDefinition, {{"definition", input}})["metafieldDefinitionCreate"]);
    }
    return error;
}
