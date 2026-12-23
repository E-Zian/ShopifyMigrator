#include "FakeShopify.h"
#include "MainWindow.h"
#include "ProductCopier.h"
#include "StoreDialog.h"

#include <QtTest>
#include <QtWidgets>

static Store fakeStore(const FakeShopify &server, const QString &name) {
    Store s;
    s.id = s.name = name;
    s.domain = name.toLower() + ".myshopify.com";
    s.auth = Store::Auth::AccessToken;
    s.secret = "good-token";
    s.testUrl = server.url();
    return s;
}
static CancelFlag flag() { return std::make_shared<std::atomic<bool>>(false); }
// Write "gid:" and "https:" without the slashes: moc takes a // inside a raw string for a comment.
static QJsonObject json(QByteArray text) {
    text.replace("\"gid:", "\"gid://").replace("\"https:", "\"https://");
    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(text, &error);
    if (error.error)
        qFatal("bad test json: %s", qPrintable(error.errorString()));
    return doc.object();
}

class StoreTests : public QObject {
    Q_OBJECT
private slots:
    void domains() {
        for (const char *ok : {"my-shop", " My-Shop.myshopify.com ", "https://my-shop.myshopify.com/admin",
                               "https://admin.shopify.com/store/my-shop/products?x=1"})
            QCOMPARE(normalizeDomain(ok), "my-shop.myshopify.com");
        for (const char *bad : {"", "example.com", "my-shop.myshopify.com.evil.com", "evil.com/my-shop.myshopify.com",
                                "x@evil.com", "my shop", "https://evil.com#.myshopify.com"})
            QCOMPARE(normalizeDomain(bad), "");
    }
    void savesEncrypted() {
        QTemporaryDir dir;
        const QString path = dir.filePath("sub/stores.json");
        const StoreRepository repository(path);
        Store s;
        s.id = "1"; s.name = "Größe"; s.domain = "a.myshopify.com"; s.clientId = "cid"; s.secret = "shpss_topsecret";
        QString error;
        QVERIFY2(repository.save({s}, &error), qPrintable(error));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray content = file.readAll();
        QVERIFY(!content.contains("topsecret") && !content.contains(QByteArray("shpss_topsecret").toBase64()));
        QString warning;
        const QList<Store> loaded = repository.load(&warning);
        QCOMPARE(warning, "");
        QCOMPARE(loaded.size(), 1);
        QCOMPARE(loaded[0].secret, s.secret);
        QCOMPARE(loaded[0].name, s.name);
        QCOMPARE(loaded[0].clientId, "cid");
    }
    void keepsDamagedFile() {
        QTemporaryDir dir;
        QFile file(dir.filePath("stores.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("[{broken");
        file.close();
        QString warning;
        QVERIFY(StoreRepository(file.fileName()).load(&warning).isEmpty());
        QVERIFY(warning.contains("damaged"));
        QCOMPARE(QDir(dir.path()).entryList({"stores.json.damaged-*"}).size(), 1);
    }
    void reportsLockedSecret() {
        QTemporaryDir dir;
        QFile file(dir.filePath("stores.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(R"([{"id":"1","name":"Prod","domain":"a.myshopify.com","auth":"token","secret":"AAAA"}])");
        file.close();
        QString warning;
        QCOMPARE(StoreRepository(file.fileName()).load(&warning).size(), 1);
        QVERIFY(warning.contains("Prod"));
    }
    void exportsWithPassword() {
        const QList<Store> stores = twoStores();
        const QByteArray content = exportStores(stores, "correct horse");
        for (const char *hidden : {"topsecret", "Staging", "staging.myshopify.com", "cid"})
            QVERIFY(!content.contains(hidden));
        QVERIFY(content != exportStores(stores, "correct horse")); // fresh salt and nonce every time
        QString error;
        const QJsonObject file = openStoreFile(content, &error);
        const QList<Store> loaded = importStores(file, "correct horse", &error);
        QCOMPARE(error, "");
        QCOMPARE(loaded.size(), 2);
        QCOMPARE(loaded[0].name, "Staging");
        QCOMPARE(loaded[0].clientId, "cid");
        QCOMPARE(loaded[0].secret, "shpss_topsecret");
        QCOMPARE(loaded[1].secret, "shpat_topsecret");
        QVERIFY(loaded[1].auth == Store::Auth::AccessToken);
        QVERIFY(loaded[0].id != stores[0].id && loaded[0].id != loaded[1].id);

        for (const char *wrong : {"", "Correct horse"}) {
            error.clear();
            QVERIFY(importStores(file, wrong, &error).isEmpty());
            QVERIFY(error.contains("password is wrong"));
        }
        for (const char *key : {"salt", "nonce", "tag", "encrypted"}) {
            QByteArray part = QByteArray::fromBase64(file[key].toString().toLatin1());
            part[0] = char(part[0] ^ 1);
            for (const QByteArray &bad : {part, QByteArray()}) {
                QJsonObject changed = file;
                changed[key] = QString::fromLatin1(bad.toBase64());
                error.clear();
                QVERIFY(importStores(changed, "correct horse", &error).isEmpty());
                QVERIFY(!error.isEmpty());
            }
        }
    }
    void exportsWithoutSecrets() {
        const QByteArray content = exportStores(twoStores(), "");
        QVERIFY(content.contains("Staging") && !content.contains("topsecret"));
        QString error;
        const QJsonObject file = openStoreFile(content, &error);
        QVERIFY(!file.contains("encrypted"));
        const QList<Store> loaded = importStores(file, "", &error);
        QCOMPARE(error, "");
        QCOMPARE(loaded.size(), 2);
        QCOMPARE(loaded[0].secret, "");
        // Saved like this, the next start asks for the secret instead of blaming Windows.
        QTemporaryDir dir;
        const StoreRepository repository(dir.filePath("stores.json"));
        QVERIFY(repository.save(loaded, &error));
        QString warning;
        repository.load(&warning);
        QVERIFY(warning.contains("No secret is saved yet for: Staging, Production") && !warning.contains("Windows"));
    }
    void rejectsBadExportFiles() {
        const auto problem = [](const QByteArray &content) {
            QString error;
            const QJsonObject file = openStoreFile(content, &error);
            if (error.isEmpty() && !importStores(file, "", &error).isEmpty())
                return QString("accepted");
            return error;
        };
        for (const char *content : {"", "hello", "[]", "{}"})
            QVERIFY(problem(content).contains("not a Shopify Migrator export"));
        QVERIFY(problem(R"({"type":"ShopifyMigrator stores","version":2})").contains("different version"));
        QVERIFY(problem(R"({"type":"ShopifyMigrator stores","version":1})").contains("no stores"));
        QVERIFY(problem(R"({"type":"ShopifyMigrator stores","version":1,"stores":[{"name":"X","domain":"evil.com"}]})").contains("damaged"));
        QVERIFY(problem(R"({"type":"ShopifyMigrator stores","version":1,"stores":[{"domain":"a.myshopify.com"}]})").contains("damaged"));
    }
    void importKeepsExistingStores() {
        QList<Store> stores = twoStores();
        QList<Store> imported = twoStores();
        imported[0].secret = "other";              // same address: must not replace the saved secret
        imported[1].domain = "new.myshopify.com";  // new address, but its name is taken
        QCOMPARE(addMissingStores(stores, imported), 1);
        QCOMPARE(stores.size(), 3);
        QCOMPARE(stores[0].secret, "shpss_topsecret");
        QCOMPARE(stores[2].name, "Production (2)");
    }

private:
    static QList<Store> twoStores() {
        Store a, b;
        a.id = "1"; a.name = "Staging"; a.domain = "staging.myshopify.com"; a.clientId = "cid"; a.secret = "shpss_topsecret";
        b.id = "2"; b.name = "Production"; b.domain = "production.myshopify.com"; b.secret = "shpat_topsecret";
        b.auth = Store::Auth::AccessToken;
        return {a, b};
    }
};

class ClientTests : public QObject {
    Q_OBJECT
    static constexpr auto kRead = "query ShopInfo { shop { name } }";
    static constexpr auto kWrite = "mutation SetMetafield { x }";
private slots:
    void exchangesClientSecretAndRefreshes() {
        FakeShopify server;
        Store s = fakeStore(server, "A");
        s.auth = Store::Auth::ClientCredentials;
        s.clientId = "id&1";
        s.secret = "right+/=";
        ShopifyClient client(s, flag());
        QCOMPARE(at(client.run(kRead), "shop.name").toString(), "Fake");
        client.run(kRead);
        QCOMPARE(server.tokenRequests.size(), 1);
        QCOMPARE(server.tokenRequests[0], "grant_type=client_credentials&client_id=id%261&client_secret=right%2B%2F%3D");
        server.validToken = "new-token"; // the old one expired
        client.run(kRead);
        QCOMPARE(server.tokenRequests.size(), 2);
    }
    void wrongSecretsAreFatal() {
        FakeShopify server;
        Store s = fakeStore(server, "A");
        s.secret = "bad";
        for (auto auth : {Store::Auth::AccessToken, Store::Auth::ClientCredentials}) {
            s.auth = auth;
            try {
                ShopifyClient(s, flag()).run(kRead);
                QFAIL("should throw");
            } catch (const ApiError &e) {
                QVERIFY(e.fatal);
                QVERIFY(!e.text().contains("bad"));
            }
        }
    }
    void waitsWhenThrottled() {
        FakeShopify server;
        server.raw["ShopInfo"] = {{200, R"({"errors":[{"message":"Throttled","extensions":{"code":"THROTTLED"}}],"extensions":{"cost":
            {"requestedQueryCost":50,"throttleStatus":{"currentlyAvailable":0,"restoreRate":100}}}})"}, {429, ""}};
        ShopifyClient(fakeStore(server, "A"), flag()).run(kRead);
        QCOMPARE(server.requests.size(), 3);
    }
    void retriesReadsButNeverWrites() {
        FakeShopify server;
        ShopifyClient client(fakeStore(server, "A"), flag());
        server.raw["ShopInfo"] = {{502, ""}};
        client.run(kRead);
        QCOMPARE(server.requests.size(), 2);
        server.raw["SetMetafield"] = {{502, ""}};
        QVERIFY_THROWS_EXCEPTION(ApiError, client.run(kWrite));
        QCOMPARE(server.requests.size(), 3);
    }
    void deniedFieldsWarnButOtherErrorsFail() {
        FakeShopify server;
        ShopifyClient client(fakeStore(server, "A"), flag());
        QStringList warnings;
        client.onWarning = [&](const QString &w) { warnings << w; };
        const QByteArray denied = R"({"data":{"shop":{"name":null}},"errors":[{"message":"Access denied for x","extensions":{"code":"ACCESS_DENIED"}}]})";
        server.raw["ShopInfo"] = {{200, denied}, {200, denied}, {200, R"({"data":{"shop":null},"errors":[{"message":"Boom"}]})"}};
        client.run(kRead);
        client.run(kRead);
        QCOMPARE(warnings.size(), 1);
        QVERIFY_THROWS_EXCEPTION(ApiError, client.run(kRead));
    }
    void findsMissingPermissions() {
        const QJsonObject info = json(R"({"currentAppInstallation":{"accessScopes":[{"handle":"write_inventory"},{"handle":"write_files"}]}})");
        QCOMPARE(missingScopes(info, {"read_files", "write_files"}), QStringList());
        QCOMPARE(missingScopes(info, kStockScopes), QStringList{"read_locations"}); // what a real store reported
        QCOMPARE(missingScopes(info, kPublishScopes), QStringList{"write_publications"});
        QCOMPARE(missingScopes(json(R"({"currentAppInstallation":{"accessScopes":[{"handle":"write_channels"}]}})"), kPublishScopes), QStringList());
    }
    void cancels() {
        FakeShopify server;
        const CancelFlag cancel = flag();
        ShopifyClient client(fakeStore(server, "A"), cancel);
        *cancel = true;
        QVERIFY_THROWS_EXCEPTION(Cancelled, client.run(kRead));
    }
};

// Two stores. The source holds "shirt" (rich) and "mug" (simple).
struct Shops {
    FakeShopify from, to;
    QStringList log;
    CopySummary summary;

    static QJsonObject variant(const QString &id, const QString &size, const QJsonArray &metafields = {}) {
        QJsonObject v = json(R"({"position":1,"price":"19.90","compareAtPrice":"25.00","sku":"SKU-1","inventoryPolicy":"DENY",
            "taxable":true,"taxCode":null,"showUnitPrice":false,"requiresComponents":false,"unitPriceMeasurement":null,
            "barcodes":{"nodes":[{"value":"123","type":null}]},"media":{"nodes":[{"id":"gid:shopify/MediaImage/1"}]},
            "inventoryItem":{"tracked":true,"requiresShipping":true,"harmonizedSystemCode":null,"countryCodeOfOrigin":"IT",
              "provinceCodeOfOrigin":null,"unitCost":{"amount":"7.5"},"measurement":{"weight":{"unit":"KILOGRAMS","value":0.4}},
              "countryHarmonizedSystemCodes":{"nodes":[],"pageInfo":{"hasNextPage":false}}}})");
        v["id"] = id;
        v["title"] = size;
        v["selectedOptions"] = QJsonArray{QJsonObject{{"name", "Size"}, {"value", size}, {"optionValue", QJsonObject{{"linkedMetafieldValue", QJsonValue()}}}}};
        v["metafields"] = FakeShopify::page(metafields);
        return v;
    }
    static QJsonObject metafield(const QString &key, const QString &type, const QString &value) {
        return {{"namespace", "custom"}, {"key", key}, {"type", type}, {"value", value}};
    }

    Shops() {
        from.on["ProductDetails"] = [](const QJsonObject &v) {
            QJsonObject p = json(R"({"descriptionHtml":"<p>Hi</p>","vendor":"Acme","productType":"Top","tags":["approved"],
                "templateSuffix":null,"giftCardTemplateSuffix":null,"isGiftCard":false,"requiresSellingPlan":false,"combinedListingRole":null,
                "seo":{"title":"T","description":null},"category":{"id":"gid:shopify/TaxonomyCategory/aa-1"},
                "options":[{"name":"Size","position":1,"linkedMetafield":null,"optionValues":[{"name":"S"},{"name":"M"}]}]})");
            const QString id = v["id"].toString();
            p["id"] = id;
            p["title"] = p["handle"] = id.section('/', -1);
            return QJsonObject{{"product", p}};
        };
        from.on["ProductMedia"] = [this](const QJsonObject &v) {
            QJsonArray media;
            if (v["id"].toString().endsWith("shirt"))
                media = {QJsonObject{{"__typename", "MediaImage"}, {"id", "gid://shopify/MediaImage/1"}, {"alt", "Front"}, {"status", "READY"},
                                     {"image", QJsonObject{{"url", "https://cdn.shopify.com/s/front.jpg?v=1"}}}, {"imageSource", QJsonObject{{"fileSize", 100}}}},
                         QJsonObject{{"__typename", "Video"}, {"id", "gid://shopify/Video/2"}, {"alt", ""}, {"status", "READY"}, {"filename", "spin.mp4"},
                                     {"videoSource", QJsonObject{{"url", from.url("/spin.mp4")}, {"mimeType", "video/mp4"}, {"fileSize", 9}}}}};
            return FakeShopify::product("media", FakeShopify::page(media));
        };
        from.files["/spin.mp4"] = "MOVIEDATA";
        from.on["ProductVariants"] = [](const QJsonObject &v) {
            const bool second = v.contains("after");
            const QJsonArray nodes{second ? variant("gid://shopify/ProductVariant/m", "M")
                                          : variant("gid://shopify/ProductVariant/s", "S", {metafield("fit", "single_line_text_field", "Slim")})};
            return FakeShopify::product("variants", FakeShopify::page(nodes, !second));
        };
        from.on["ProductCollections"] = [](auto &) {
            return FakeShopify::product("collections", FakeShopify::page({
                json(R"({"id":"c1","title":"Summer","handle":"summer","ruleSet":null})"),
                json(R"({"id":"c2","title":"All tagged","handle":"tagged","ruleSet":{"appliedDisjunctively":true}})"),
                json(R"({"id":"c3","title":"Gone","handle":"gone","ruleSet":null})")}));
        };
        from.on["OwnerMetafields"] = [](const QJsonObject &v) {
            QJsonArray m;
            if (v["id"].toString().endsWith("shirt"))
                m = {metafield("care", "multi_line_text_field", "Wash cold"),
                     metafield("material", "metaobject_reference", "gid://shopify/Metaobject/5"),
                     metafield("related", "list.product_reference", R"(["gid://shopify/Product/mug","gid://shopify/Product/lost"])"),
                     QJsonObject{{"namespace", "app--1--x"}, {"key", "k"}, {"type", "json"}, {"value", "{}"}}};
            return QJsonObject{{"node", QJsonObject{{"metafields", FakeShopify::page(m)}}}};
        };
        from.on["Reference"] = [](const QJsonObject &v) {
            const QString id = v["id"].toString(), handle = id.section('/', -1);
            QJsonObject node{{"__typename", id.section('/', -2, -2)}, {"handle", handle}};
            if (id.contains("Metaobject"))
                node["type"] = "material";
            return QJsonObject{{"node", node}};
        };
        from.on["Definitions"] = [](const QJsonObject &v) {
            QJsonArray d;
            if (v["owner"].toString() == "PRODUCT")
                d = {json(R"({"namespace":"custom","key":"material","type":{"name":"metaobject_reference"}})")};
            return QJsonObject{{"metafieldDefinitions", FakeShopify::page(d)}};
        };
        from.on["Definition"] = [](auto &) {
            return json(R"({"metafieldDefinitions":{"nodes":[{"namespace":"custom","key":"material","name":"Material","description":null,
                "pinnedPosition":1,"type":{"name":"metaobject_reference"},"validations":[{"name":"metaobject_definition_id","value":"gid:shopify/MetaobjectDefinition/77"}],
                "access":{"storefront":"PUBLIC_READ","customerAccount":"NONE"},"capabilities":{"adminFilterable":{"enabled":true},"uniqueValues":{"enabled":false}},
                "constraints":null,"standardTemplate":null}]}})");
        };

        to.on["FindCollection"] = [](const QJsonObject &v) {
            const QString h = v["handle"].toString();
            if (h == "gone")
                return QJsonObject{{"collectionByIdentifier", QJsonValue()}};
            return QJsonObject{{"collectionByIdentifier", QJsonObject{{"id", "gid://shopify/Collection/" + h},
                {"ruleSet", h == "tagged" ? QJsonValue(QJsonObject{{"appliedDisjunctively", true}}) : QJsonValue()}}}};
        };
        to.on["FindMetaobject"] = [](auto &) { return json(R"({"metaobjectByHandle":{"id":"gid:shopify/Metaobject/905"}})"); };
        to.on["FindMetaobjectDefinition"] = [](auto &) { return json(R"({"metaobjectDefinitionByType":{"id":"gid:shopify/MetaobjectDefinition/977"}})"); };
        to.on["CreateDefinition"] = [](auto &) { return json(R"({"metafieldDefinitionCreate":{"createdDefinition":{"id":"1"},"userErrors":[]}})"); };
        to.on["StagedUpload"] = [this](auto &) {
            return QJsonObject{{"stagedUploadsCreate", QJsonObject{{"userErrors", QJsonArray()}, {"stagedTargets", QJsonArray{QJsonObject{
                {"url", to.url("/upload")}, {"resourceUrl", "https://staged.example/spin"}, {"parameters", QJsonArray{QJsonObject{{"name", "key"}, {"value", "abc"}}}}}}}}}};
        };
    }

    void run(const QStringList &handles, bool update = false, const QString &stockLocation = {}, int stock = 0,
             bool active = false, const QList<SalesChannel> &channels = {}) {
        QStringList ids;
        for (const QString &h : handles)
            ids << "gid://shopify/Product/" + h;
        ShopifyClient a(fakeStore(from, "Staging"), flag()), b(fakeStore(to, "Production"), flag());
        ProductCopier copier(a, b, {update, active, stockLocation, stock, channels});
        copier.mediaWaitMs = 0;
        copier.onLog = [this](LogLevel, const QString &t) { log << t; };
        summary = copier.run(ids);
    }
    bool logged(const QString &text) const {
        return std::any_of(log.begin(), log.end(), [&](const QString &l) { return l.contains(text); });
    }
};

class CopierTests : public QObject {
    Q_OBJECT
private slots:
    void copiesEverything() {
        Shops s;
        s.run({"shirt"});
        QCOMPARE(s.summary.created, 1);
        const QList<QJsonObject> sent = s.to.sent("SetProduct");
        QCOMPARE(sent.size(), 1);
        QVERIFY(!sent[0].contains("identifier"));
        const QJsonObject in = sent.at(0)["input"].toObject();
        QCOMPARE(in["status"].toString(), "DRAFT");
        QCOMPARE(in["handle"].toString(), "shirt");
        QCOMPARE(in["category"].toString(), "gid://shopify/TaxonomyCategory/aa-1");
        QCOMPARE(in["collections"].toArray(), QJsonArray{"gid://shopify/Collection/summer"});
        QVERIFY(s.logged("collection \"Gone\""));
        QVERIFY(!s.logged("All tagged"));

        const QJsonArray files = in["files"].toArray();
        QCOMPARE(files.size(), 2);
        QCOMPARE(files.at(0)["originalSource"].toString(), "https://cdn.shopify.com/s/front.jpg?v=1");
        QCOMPARE(files.at(0)["alt"].toString(), "Front");
        QCOMPARE(files.at(1)["originalSource"].toString(), "https://staged.example/spin");
        QCOMPARE(s.to.uploads.size(), 1);
        QVERIFY(s.to.uploads[0].contains("MOVIEDATA") && s.to.uploads[0].contains("name=\"key\""));
        QVERIFY(s.to.uploads[0].indexOf("abc") < s.to.uploads[0].indexOf("MOVIEDATA")); // storage needs the file last

        const QJsonArray variants = in["variants"].toArray();
        QCOMPARE(variants.size(), 2); // two pages
        QCOMPARE(variants.at(0)["file"].toObject(), files[0].toObject());
        QCOMPARE(variants.at(0)["price"].toString(), "19.90");
        QCOMPARE(at(variants[0], "inventoryItem.cost").toString(), "7.5");
        QCOMPARE(at(variants[0], "inventoryItem.measurement.weight.value").toDouble(), 0.4);
        QCOMPARE(variants.at(0)["metafields"].toArray().at(0)["value"].toString(), "Slim");
        QCOMPARE(variants.at(1)["optionValues"].toArray().at(0)["name"].toString(), "M");
        QVERIFY(!variants[0].toObject().contains("inventoryQuantities"));

        const QJsonArray metafields = in["metafields"].toArray();
        QCOMPARE(metafields.size(), 2); // "related" waits, the other app's metafield is reported
        QCOMPARE(metafields.at(1)["value"].toString(), "gid://shopify/Metaobject/905");
        QVERIFY(s.logged("belongs to another app"));

        const QJsonObject definition = s.to.sent("CreateDefinition").value(0)["definition"].toObject();
        QCOMPARE(definition["validations"].toArray().at(0)["value"].toString(), "gid://shopify/MetaobjectDefinition/977");
        QCOMPARE(definition["capabilities"].toObject().keys(), QStringList{"adminFilterable"});
    }
    void linksProductsCopiedLaterInTheRun() {
        Shops s;
        QSet<QString> saved;
        s.to.on["SetProduct"] = [&](const QJsonObject &v) {
            saved << v["input"]["handle"].toString();
            return FakeShopify::saved("gid://shopify/Product/new-" + v["input"]["handle"].toString());
        };
        s.to.on["FindProduct"] = [&](const QJsonObject &v) {
            const QString h = v["handle"].toString();
            return QJsonObject{{"productByIdentifier", saved.contains(h) ? QJsonValue(QJsonObject{{"id", "gid://shopify/Product/new-" + h}}) : QJsonValue()}};
        };
        s.run({"shirt", "mug"});
        QCOMPARE(s.summary.created, 2);
        const QList<QJsonObject> set = s.to.sent("SetMetafield");
        QCOMPARE(set.size(), 1);
        const QJsonObject m = set.at(0)["metafields"].toArray()[0].toObject();
        QCOMPARE(m["ownerId"].toString(), "gid://shopify/Product/new-shirt");
        const QString linked = "[\"gid://shopify/Product/new-mug\"]";
        QCOMPARE(m["value"].toString(), linked);
        QVERIFY(s.logged("product \"lost\""));
    }
    void uploadsImagesWhenTheDuplicateCheckIsRefused() {
        Shops s;
        const QByteArray denied = R"({"data":null,"errors":[{"message":"Access denied for files field.","extensions":{"code":"ACCESS_DENIED"}}]})";
        s.to.raw["FindFiles"] = {{200, denied}, {200, denied}};
        s.run({"shirt"});
        QCOMPARE(s.summary.created, 1);
        const QJsonArray files = at(s.to.sent("SetProduct").value(0), "input.files").toArray();
        QCOMPARE(files.size(), 2);
        QCOMPARE(files.at(0)["originalSource"].toString(), "https://cdn.shopify.com/s/front.jpg?v=1");
        QCOMPARE(s.log.filter("Could not check which files").size(), 1);
        QVERIFY(!s.logged("front.jpg was not copied"));
    }
    void setsTheSameStockOnEveryTrackedVariant() {
        Shops s;
        s.from.on["ProductVariants"] = [](auto &) {
            QJsonArray variants;
            for (const auto &[size, tracked] : {std::tuple("S", true), std::tuple("M", true), std::tuple("L", false)}) {
                QJsonObject v = Shops::variant(size, size), item = v["inventoryItem"].toObject();
                item["tracked"] = tracked;
                v["inventoryItem"] = item;
                variants << v;
            }
            return FakeShopify::product("variants", FakeShopify::page(variants));
        };
        s.run({"mug"}, false, "gid://shopify/Location/7", 1000);
        const QJsonArray variants = at(s.to.sent("SetProduct").value(0), "input.variants").toArray();
        const auto stock = [&](int i) { return variants.at(i)["inventoryQuantities"].toArray(); };
        QCOMPARE(stock(0).size(), 1);
        QCOMPARE(stock(0).at(0)["quantity"].toInt(), 1000);
        QCOMPARE(stock(0).at(0)["name"].toString(), "available");
        QCOMPARE(stock(0).at(0)["locationId"].toString(), "gid://shopify/Location/7");
        QCOMPARE(stock(1).at(0)["quantity"].toInt(), 1000);
        QVERIFY(s.logged("does not track quantity"));
        QVERIFY(stock(2).isEmpty());

        // The same copy as an update must not touch live stock.
        s.to.on["FindProduct"] = [](auto &) { return json(R"({"productByIdentifier":{"id":"gid:shopify/Product/1"}})"); };
        s.to.on["ProductVariants"] = [](auto &) { return FakeShopify::product("variants", FakeShopify::page({})); };
        s.run({"mug"}, true, "gid://shopify/Location/7", 1000);
        QCOMPARE(s.summary.updated, 1);
        QVERIFY(s.logged("stock was not changed"));
        for (const QJsonValue &v : at(s.to.sent("SetProduct").value(1), "input.variants").toArray())
            QVERIFY(!v.toObject().contains("inventoryQuantities"));
    }
    void setsProductsActiveOnRequest() {
        Shops s;
        s.run({"mug"}, false, {}, 0, true);
        QCOMPARE(at(s.to.sent("SetProduct").value(0), "input.status").toString(), "ACTIVE");
        QVERIFY(s.logged("copied and set as active"));
        s.to.on["FindProduct"] = [](auto &) { return json(R"({"productByIdentifier":{"id":"gid:shopify/Product/1"}})"); };
        s.to.on["ProductVariants"] = [](auto &) { return FakeShopify::product("variants", FakeShopify::page({})); };
        s.run({"mug"}, true, {}, 0, true);
        QCOMPARE(at(s.to.sent("SetProduct").value(1), "input.status").toString(), "ACTIVE");
        QVERIFY(s.logged("updated and set as active"));
    }
    void publishesToChosenChannels() {
        Shops s;
        s.to.on["Publish"] = [](const QJsonObject &v) {
            const bool bad = at(v["input"].toArray().at(0), "publicationId").toString() == "pub-bad";
            return QJsonObject{{"publishablePublish", QJsonObject{{"userErrors", bad ? QJsonArray{QJsonObject{{"message", "Not allowed"}}} : QJsonArray()}}}};
        };
        s.run({"mug"});
        QVERIFY(s.to.sent("Publish").isEmpty()); // only on request
        s.run({"mug"}, false, {}, 0, true, {{"pub-bad", "POS"}, {"pub-buy", "Buy Button"}});
        const auto sent = s.to.sent("Publish");
        QCOMPARE(sent.size(), 2); // a refused channel does not stop the next one
        QCOMPARE(sent[1]["id"].toString(), "gid://shopify/Product/new-mug");
        QCOMPARE(at(sent[1]["input"].toArray().at(0), "publicationId").toString(), "pub-buy");
        QVERIFY(s.logged("mug: published to Buy Button."));
        QVERIFY(s.logged("mug: was not published to POS. Not allowed"));
        QCOMPARE(s.summary.created, 1);
        QCOMPARE(s.summary.failed, 0);

        // Skipped products are left alone, updated ones are published.
        s.to.on["FindProduct"] = [](auto &) { return json(R"({"productByIdentifier":{"id":"gid:shopify/Product/1"}})"); };
        s.to.on["ProductVariants"] = [](auto &) { return FakeShopify::product("variants", FakeShopify::page({})); };
        s.run({"mug"}, false, {}, 0, false, {{"pub-buy", "Buy Button"}});
        QCOMPARE(s.to.sent("Publish").size(), 2);
        s.run({"mug"}, true, {}, 0, false, {{"pub-buy", "Buy Button"}});
        QCOMPARE(s.to.sent("Publish").size(), 3);

        // A rejected token stops the run and says what is left to do.
        s.log.clear();
        s.to.raw["Publish"] = {{401, "{}"}};
        s.run({"mug"}, true, {}, 0, false, {{"pub-buy", "Buy Button"}});
        QVERIFY(s.logged("was not published to its sales channels because the copy stopped early"));
    }
    void skipsExistingByDefault() {
        Shops s;
        s.to.on["FindProduct"] = [](auto &) { return json(R"({"productByIdentifier":{"id":"gid:shopify/Product/1"}})"); };
        s.run({"shirt"});
        QCOMPARE(s.summary.skipped, 1);
        QVERIFY(s.to.sent("SetProduct").isEmpty());
    }
    void updateKeepsWhatOnlyTheTargetHas() {
        Shops s;
        s.to.on["FindProduct"] = [](const QJsonObject &v) {
            return v["handle"].toString() == "shirt" ? json(R"({"productByIdentifier":{"id":"gid:shopify/Product/1"}})")
                                                     : json(R"({"productByIdentifier":null})");
        };
        s.to.on["ProductVariants"] = [](auto &) {
            return FakeShopify::product("variants", FakeShopify::page({Shops::variant("live-m", "M", {Shops::metafield("bin", "single_line_text_field", "A7")})}));
        };
        s.to.on["OwnerMetafields"] = [](auto &) {
            return QJsonObject{{"node", QJsonObject{{"metafields", FakeShopify::page({
                Shops::metafield("care", "multi_line_text_field", "Old"), Shops::metafield("rating", "number_decimal", "4.8"),
                Shops::metafield("related", "list.product_reference", R"(["live"])")})}}}};
        };
        s.to.on["ProductCollections"] = [](auto &) {
            return FakeShopify::product("collections", FakeShopify::page({json(R"({"id":"gid:shopify/Collection/live","ruleSet":null})")}));
        };
        s.to.on["FindFiles"] = [](auto &) {
            return QJsonObject{{"files", FakeShopify::page({json(R"({"__typename":"MediaImage","id":"gid:shopify/MediaImage/88","fileStatus":"READY",
                "image":{"url":"https:cdn.shopify.com/t/front.jpg?v=9"},"imageSource":{"fileSize":100}})")})}};
        };
        s.run({"shirt"}, true);
        QCOMPARE(s.summary.updated, 1);
        const QJsonObject sent = s.to.sent("SetProduct").value(0), in = sent["input"].toObject();
        QCOMPARE(at(sent, "identifier.id").toString(), "gid://shopify/Product/1");
        QVERIFY(!in.contains("status"));
        QCOMPARE(in["collections"].toArray(), (QJsonArray{"gid://shopify/Collection/live", "gid://shopify/Collection/summer"}));
        const QJsonArray variants = in["variants"].toArray();
        QVERIFY(!variants[0].toObject().contains("id")); // S is new
        QCOMPARE(variants.at(1)["id"].toString(), "live-m");
        QCOMPARE(variants.at(1)["metafields"].toArray().at(0)["value"].toString(), "A7");
        QMap<QString, QString> values;
        for (const QJsonValue &m : in["metafields"].toArray())
            values[m["key"].toString()] = m["value"].toString();
        QCOMPARE(values["care"], "Wash cold");
        QCOMPARE(values["rating"], "4.8");
        const QString live = R"(["live"])";
        QCOMPARE(values["related"], live); // the staging links do not exist here, so the live ones stay
        QCOMPARE(in["files"].toArray().at(0)["id"].toString(), "gid://shopify/MediaImage/88"); // reused, not uploaded again
        QVERIFY(!in["files"].toArray()[0].toObject().contains("originalSource"));
        QVERIFY(s.to.sent("SetMetafield").isEmpty());
    }
    void updateFailsRatherThanDroppingMetafields() {
        Shops s;
        s.to.on["FindProduct"] = [](auto &) { return json(R"({"productByIdentifier":{"id":"gid:shopify/Product/1"}})"); };
        s.to.on["ProductVariants"] = [](auto &) { return FakeShopify::product("variants", FakeShopify::page({})); };
        s.to.on["SetProduct"] = [](auto &) {
            return FakeShopify::saved(QJsonValue(), {json(R"({"field":["input","metafields","0","value"],"message":"nope"})")});
        };
        s.run({"mug"}, true);
        QCOMPARE(s.summary.failed, 1);
        QCOMPARE(s.to.sent("SetProduct").size(), 1);
    }
    void newProductSurvivesRejectedMetafields() {
        Shops s;
        int calls = 0;
        s.to.on["SetProduct"] = [&](auto &) {
            if (++calls > 1)
                return FakeShopify::saved("gid://shopify/Product/9");
            return FakeShopify::saved(QJsonValue(), {json(R"({"field":["input","metafields","0","value"],"message":"nope"})"),
                                                     json(R"({"field":["input","variants","0","metafields","0"],"message":"bad fit"})")});
        };
        s.run({"shirt"});
        QCOMPARE(s.summary.created, 1);
        const QJsonObject in = s.to.sent("SetProduct").value(1)["input"].toObject();
        QCOMPARE(in["metafields"].toArray().size(), 1);
        QCOMPARE(in["metafields"].toArray().at(0)["key"].toString(), "material");
        QVERIFY(in["variants"].toArray().at(0)["metafields"].toArray().isEmpty());
        QVERIFY(s.logged("custom.care was not copied. nope") && s.logged("custom.fit was not copied. bad fit"));
    }
    void oneFailureDoesNotStopTheRest() {
        Shops s;
        s.to.on["SetProduct"] = [](const QJsonObject &v) {
            return v["input"]["handle"].toString() == "shirt"
                ? FakeShopify::saved(QJsonValue(), {json(R"({"field":["input","title"],"message":"Bad title"})")})
                : FakeShopify::saved("gid://shopify/Product/2");
        };
        s.run({"shirt", "mug"});
        QCOMPARE(s.summary.failed, 1);
        QCOMPARE(s.summary.created, 1);
        QVERIFY(s.logged("shirt: Bad title"));
        QVERIFY(s.to.sent("SetMetafield").isEmpty());
    }
    void unreadableSourceListIsNotTreatedAsEmpty() {
        Shops s;
        s.from.on["OwnerMetafields"] = [](auto &) { return json(R"({"node":{"metafields":null}})"); };
        s.run({"mug"});
        QCOMPARE(s.summary.failed, 1);
        QVERIFY(s.to.sent("SetProduct").isEmpty());
    }
    void largeProductsAreSavedInTheBackground() {
        Shops s;
        s.from.on["ProductVariants"] = [](auto &) {
            QJsonArray many;
            for (int i = 0; i < 101; ++i)
                many << Shops::variant(QString("v%1").arg(i), QString::number(i));
            return FakeShopify::product("variants", FakeShopify::page(many));
        };
        s.to.on["SetProduct"] = [](auto &) {
            return json(R"({"productSet":{"product":null,"productSetOperation":{"id":"gid:shopify/ProductSetOperation/1"},"userErrors":[]}})");
        };
        s.to.on["SetProductStatus"] = [](auto &) {
            return json(R"({"productOperation":{"status":"COMPLETE","product":{"id":"gid:shopify/Product/3"},"userErrors":[]}})");
        };
        s.run({"mug"});
        QCOMPARE(s.summary.created, 1);
        QCOMPARE(s.to.sent("SetProduct").value(0)["synchronous"].toBool(), false);
    }
    void linksEveryOtherKindOfItem() {
        Shops s;
        s.from.on["OwnerMetafields"] = [](auto &) {
            const auto link = [](const QString &key, const QString &id) { return Shops::metafield(key, "mixed_reference", "gid://shopify/" + id); };
            return QJsonObject{{"node", QJsonObject{{"metafields", FakeShopify::page({link("pdf", "GenericFile/7"), link("page", "Page/size-guide"),
                link("article", "Article/news"), link("variant", "ProductVariant/1"), link("order", "Order/1")})}}}};
        };
        s.from.on["Reference"] = [](const QJsonObject &v) {
            const QString id = v["id"].toString();
            if (id.contains("GenericFile"))
                return json(R"({"node":{"__typename":"GenericFile","alt":"","url":"https:cdn.shopify.com/manual.pdf?v=1","mimeType":"application/pdf","originalFileSize":5}})");
            if (id.contains("Page"))
                return json(R"({"node":{"__typename":"Page","handle":"size-guide"}})");
            if (id.contains("Article"))
                return json(R"({"node":{"__typename":"Article","handle":"news","blog":{"handle":"b2"}}})");
            if (id.contains("Variant"))
                return json(R"({"node":{"__typename":"ProductVariant","selectedOptions":[{"name":"A","value":"1"},{"name":"B","value":"2"}],"product":{"handle":"cap"}}})");
            return json(R"({"node":{"__typename":"Order"}})");
        };
        s.from.on["Definitions"] = [](auto &) {
            return json(R"({"metafieldDefinitions":{"nodes":[{"namespace":"custom","key":"pdf","type":{"name":"mixed_reference"}}],"pageInfo":{"hasNextPage":false}}})");
        };
        s.from.on["Definition"] = [](auto &) {
            return json(R"({"metafieldDefinitions":{"nodes":[{"standardTemplate":{"namespace":"custom","key":"pdf"}}]}})");
        };
        s.to.on["EnableStandardDefinition"] = [](auto &) { return json(R"({"standardMetafieldDefinitionEnable":{"userErrors":[]}})"); };
        s.to.on["CreateFile"] = [](auto &) { return json(R"({"fileCreate":{"files":[{"id":"new-file"}],"userErrors":[]}})"); };
        s.to.on["FileStatus"] = [](auto &) { return json(R"({"node":{"fileStatus":"READY"}})"); };
        s.to.on["FindPages"] = [](auto &) { return json(R"({"pages":{"nodes":[{"id":"wrong","handle":"size-guide-2"},{"id":"new-page","handle":"size-guide"}]}})"); };
        s.to.on["FindArticles"] = [](auto &) {
            return json(R"({"articles":{"nodes":[{"id":"wrong","handle":"news","blog":{"handle":"b1"}},{"id":"new-article","handle":"news","blog":{"handle":"b2"}}]}})");
        };
        s.to.on["FindProduct"] = [](const QJsonObject &v) {
            return v["handle"].toString() == "cap" ? json(R"({"productByIdentifier":{"id":"cap"}})") : json(R"({"productByIdentifier":null})");
        };
        s.to.on["FindVariants"] = [](auto &) {
            return json(R"({"productByIdentifier":{"variants":{"nodes":[{"id":"wrong","selectedOptions":[{"name":"A","value":"2"},{"name":"B","value":"1"}]},
                {"id":"new-variant","selectedOptions":[{"name":"B","value":"2"},{"name":"A","value":"1"}]}],"pageInfo":{"hasNextPage":false}}}})");
        };
        s.run({"mug"});
        QStringList values;
        for (const QJsonValue &m : at(s.to.sent("SetProduct").value(0), "input.metafields").toArray())
            values << m["value"].toString();
        QCOMPARE(values, (QStringList{"new-file", "new-page", "new-article", "new-variant"}));
        QCOMPARE(s.to.sent("EnableStandardDefinition").size(), 1);
        QVERIFY(s.logged("order, which cannot be matched"));
    }
    void linkedOptionsKeepTheirLink() {
        Shops s;
        const auto details = s.from.on["ProductDetails"];
        s.from.on["ProductDetails"] = [details](const QJsonObject &v) {
            QJsonObject p = details(v)["product"].toObject();
            p["options"] = QJsonArray{json(R"({"name":"Size","position":1,"linkedMetafield":{"namespace":"custom","key":"material"},
                "optionValues":[{"name":"S","linkedMetafieldValue":"gid:shopify/Metaobject/5"}]})")};
            return QJsonObject{{"product", p}};
        };
        s.from.on["ProductVariants"] = [](auto &) {
            QJsonObject v = Shops::variant("v", "S");
            v["selectedOptions"] = QJsonArray{json(R"({"name":"Size","value":"S","optionValue":{"linkedMetafieldValue":"gid:shopify/Metaobject/5"}})")};
            return FakeShopify::product("variants", FakeShopify::page({v}));
        };
        s.run({"shirt"});
        const QJsonObject in = s.to.sent("SetProduct").value(0)["input"].toObject();
        QCOMPARE(at(in["productOptions"].toArray()[0], "linkedMetafield.values").toArray(), QJsonArray{"gid://shopify/Metaobject/905"});
        QCOMPARE(in["variants"].toArray().at(0)["optionValues"].toArray().at(0)["linkedMetafieldValue"].toString(), "gid://shopify/Metaobject/905");
        for (const QJsonValue &m : in["metafields"].toArray())
            QVERIFY(m["key"].toString() != "material");
    }
};

class WindowTests : public QObject {
    Q_OBJECT
    static void shot(QWidget *w, const QString &name) {
        if (const QString dir = qEnvironmentVariable("SHOT_DIR"); !dir.isEmpty())
            w->grab().save(dir + "/" + name + ".png");
    }
    static QByteArray picture(const QColor &color) {
        QImage image(120, 120, QImage::Format_RGB32);
        image.fill(color);
        QByteArray bytes;
        QBuffer buffer(&bytes);
        image.save(&buffer, "JPG");
        return bytes;
    }
    static QPushButton *button(QWidget *w, const QString &text) {
        for (QPushButton *b : w->findChildren<QPushButton *>())
            if (b->text().remove('&').startsWith(text))
                return b;
        return nullptr;
    }
private slots:
    void browseAndCopy() {
        Shops s;
        s.from.files["/shirt.jpg"] = picture(QColor("#3b82f6"));
        s.from.files["/mug.jpg"] = picture(QColor("#f97316"));
        s.from.on["ProductList"] = [&](const QJsonObject &v) {
            QJsonArray nodes;
            for (const char *h : {"shirt", "mug", "plain"}) {
                if (!v["query"].toString().isEmpty() && v["query"].toString() != h)
                    continue;
                QJsonObject p{{"id", QString("gid://shopify/Product/") + h}, {"title", h}, {"handle", h}, {"status", "ACTIVE"}, {"vendor", "Acme"},
                              {"variantsCount", QJsonObject{{"count", 2}}}, {"featuredMedia", QJsonValue()}};
                if (QString(h) != "plain")
                    p["featuredMedia"] = QJsonObject{{"preview", QJsonObject{{"image", QJsonObject{{"url", s.from.url(QString("/%1.jpg").arg(h))}}}}}};
                nodes << p;
            }
            return QJsonObject{{"products", FakeShopify::page(nodes)}};
        };
        QTemporaryDir dir;
        MainWindow window(StoreRepository(dir.filePath("stores.json")));
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        shot(&window, "1-empty");
        window.setStores({fakeStore(s.from, "Staging"), fakeStore(s.to, "Production")});
        auto *list = window.findChild<QTreeWidget *>();
        QTRY_COMPARE(list->topLevelItemCount(), 3);
        QTRY_VERIFY(list->topLevelItem(1)->icon(0).pixmap(56).toImage().pixelColor(28, 28).red() > 200); // the orange mug

        QPushButton *copy = button(&window, "Copy");
        const auto selected = [&] {
            for (QLabel *label : window.findChildren<QLabel *>())
                if (label->isVisible() && label->text().endsWith(" selected"))
                    return label->text();
            return QString();
        };
        QVERIFY(!copy->isEnabled());
        QCOMPARE(selected(), "0 products selected");
        button(&window, "Select all")->click();
        QCOMPARE(selected(), "3 products selected");
        button(&window, "Clear selection")->click();
        QCOMPARE(selected(), "0 products selected");
        list->topLevelItem(0)->setCheckState(0, Qt::Checked);
        QCOMPARE(selected(), "1 product selected");
        QCOMPARE(copy->text(), "Copy 1 product");
        // A selection survives a new search.
        window.findChild<QLineEdit *>()->setText("mug");
        button(&window, "Search")->click();
        QTRY_COMPARE(list->topLevelItemCount(), 1);
        list->topLevelItem(0)->setCheckState(0, Qt::Checked);
        QCOMPARE(copy->text(), "Copy 2 products");
        QCOMPARE(selected(), "2 products selected"); // one of them is hidden by the search
        window.findChild<QLineEdit *>()->clear();
        button(&window, "Search")->click();
        QTRY_COMPARE(list->topLevelItemCount(), 3);
        QCOMPARE(list->topLevelItem(0)->checkState(0), Qt::Checked);
        QTest::qWait(300);

        QTimer::singleShot(200, [] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box)
                qFatal("no confirmation appeared");
            shot(box, "2-confirm");
            for (QAbstractButton *b : box->buttons())
                if (box->buttonRole(b) == QMessageBox::AcceptRole)
                    b->click();
        });
        copy->click();
        QVERIFY(!copy->isEnabled());
        QTRY_VERIFY_WITH_TIMEOUT(copy->isEnabled(), 20000);
        QCOMPARE(s.to.sent("SetProduct").size(), 2);
        shot(&window, "3-done");
        const QString report = window.findChild<QPlainTextEdit *>()->toPlainText();
        QVERIFY2(report.contains("shirt: copied as a draft."), qPrintable(report));

        // Stock needs a permission and a chosen location before copying is allowed.
        auto *stock = window.findChildren<QCheckBox *>().at(0);
        for (QCheckBox *box : window.findChildren<QCheckBox *>())
            if (box->text().contains("stoc"))
                stock = box;
        const auto shows = [&](const QString &text) {
            for (QLabel *label : window.findChildren<QLabel *>())
                if (label->text().contains(text))
                    return true;
            return false;
        };
        QCheckBox *publish = nullptr;
        for (QCheckBox *box : window.findChildren<QCheckBox *>())
            if (box->text().remove('&') == "Publish to")
                publish = box;
        QVERIFY(publish && !publish->isChecked());
        publish->setChecked(true);
        QVERIFY(!copy->isEnabled());
        QTRY_VERIFY(shows("write_publications"));
        QVERIFY(!copy->isEnabled());
        publish->setChecked(false);
        QVERIFY(copy->isEnabled());
        stock->setChecked(true);
        QVERIFY(!copy->isEnabled());
        QTRY_VERIFY(shows("write_inventory, read_locations"));
        QVERIFY(!copy->isEnabled());
        s.to.on["ShopInfo"] = [](auto &) {
            return json(R"({"shop":{"name":"Fake","currencyCode":"USD"},"currentAppInstallation":{"accessScopes":[{"handle":"write_inventory"},{"handle":"read_locations"},{"handle":"write_publications"}]}})");
        };
        s.to.on["Locations"] = [](auto &) {
            return json(R"({"locations":{"nodes":[{"id":"loc-1","name":"Main hospital"},{"id":"loc-2","name":"Clinic"}],"pageInfo":{"hasNextPage":false}}})");
        };
        stock->setChecked(false);
        QVERIFY(copy->isEnabled());
        stock->setChecked(true);
        QComboBox *location = nullptr;
        for (QComboBox *box : window.findChildren<QComboBox *>())
            if (box->accessibleName().startsWith("Location"))
                location = box;
        QTRY_COMPARE(location->count(), 2);
        QVERIFY(!copy->isEnabled()); // several locations, none chosen yet
        location->setCurrentIndex(1);
        QCOMPARE(window.findChild<QSpinBox *>()->value(), 1000);
        window.findChild<QSpinBox *>()->setValue(250);
        QVERIFY(copy->isEnabled());
        for (QCheckBox *box : window.findChildren<QCheckBox *>())
            if (box->text().contains("ctive")) {
                QVERIFY(!box->isChecked()); // drafts by default
                box->setChecked(true);
            }
        s.to.on["Channels"] = [](auto &) {
            return json(R"({"publications":{"nodes":[{"id":"pub-1","name":"Online Store"},{"id":"pub-2","name":"Buy Button"}],"pageInfo":{"hasNextPage":false}}})");
        };
        s.to.on["Publish"] = [](auto &) { return json(R"({"publishablePublish":{"userErrors":[]}})"); };
        publish->setChecked(true);
        QVERIFY(!copy->isEnabled());
        const auto channel = [&](const QString &name) {
            for (QCheckBox *box : window.findChildren<QCheckBox *>())
                if (box->text() == name)
                    return box;
            return static_cast<QCheckBox *>(nullptr);
        };
        QTRY_VERIFY(channel("Buy Button"));
        QVERIFY(!channel("Online Store")->isChecked() && !channel("Buy Button")->isChecked());
        QVERIFY(!copy->isEnabled()); // no channel chosen yet
        channel("Buy Button")->setChecked(true);
        QVERIFY(copy->isEnabled());
        // The choice is remembered when the list is loaded again, for example for another store.
        publish->setChecked(false);
        publish->setChecked(true);
        QTRY_VERIFY(channel("Buy Button") && channel("Buy Button")->isChecked());
        QVERIFY(!channel("Online Store")->isChecked() && button(&window, "Buy Button"));
        button(&window, "Buy Button")->menu()->popup(window.mapToGlobal(QPoint(40, 40)));
        shot(button(&window, "Buy Button")->menu(), "10-channels");
        button(&window, "Buy Button")->menu()->close();
        shot(&window, "6-stock");
        QTimer::singleShot(200, [] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            QVERIFY(box && box->informativeText().contains("Clinic") && box->informativeText().contains("set as active")
                    && box->informativeText().contains("published to Buy Button"));
            shot(box, "7-stock-confirm");
            for (QAbstractButton *b : box->buttons())
                if (box->buttonRole(b) == QMessageBox::AcceptRole)
                    b->click();
        });
        copy->click();
        QTRY_VERIFY_WITH_TIMEOUT(copy->isEnabled(), 20000);
        QCOMPARE(s.to.sent("SetProduct").size(), 4);
        QCOMPARE(at(s.to.sent("SetProduct").value(3), "input.status").toString(), "ACTIVE");
        QCOMPARE(at(at(s.to.sent("SetProduct").value(3), "input.variants").toArray().at(0)["inventoryQuantities"].toArray().at(0), "locationId").toString(), "loc-2");
        QCOMPARE(at(at(s.to.sent("SetProduct").value(3), "input.variants").toArray().at(0)["inventoryQuantities"].toArray().at(0), "quantity").toInt(), 250);
        QCOMPARE(s.to.sent("Publish").size(), 2);
        QCOMPARE(at(s.to.sent("Publish").value(0)["input"].toArray().at(0), "publicationId").toString(), "pub-2");
        stock->setChecked(false);
        publish->setChecked(false);

        // The same store on both sides cannot be copied.
        const auto boxes = window.findChildren<QComboBox *>();
        boxes[1]->setCurrentIndex(boxes[0]->currentIndex());
        QVERIFY(!copy->isEnabled());
    }
    void closesWhileLoading() {
        Shops s;
        QTemporaryDir dir;
        MainWindow window(StoreRepository(dir.filePath("stores.json")));
        window.setStores({fakeStore(s.from, "Staging")});
    }
    void addsAStore() {
        FakeShopify server;
        QTemporaryDir dir;
        const QString path = dir.filePath("stores.json");
        MainWindow window((StoreRepository(path)));
        QTimer::singleShot(100, [&] {
            QWidget *manage = QApplication::activeModalWidget();
            QTimer::singleShot(100, [&] {
                QWidget *form = QApplication::activeModalWidget();
                const auto boxes = form->findChildren<QLineEdit *>();
                button(form, "Save")->click(); // incomplete, so it must stay open
                QCOMPARE(QApplication::activeModalWidget(), form);
                boxes[0]->setText("Staging");
                boxes[1]->setText("https://admin.shopify.com/store/my-staging");
                boxes[2]->setText("client");
                boxes[3]->setText("hunter2");
                QCOMPARE(boxes[3]->echoMode(), QLineEdit::Password);
                shot(form, "4-form");
                button(form, "Save")->click();
            });
            button(manage, "Add store")->click();
            shot(manage, "5-manage");
            button(manage, "Close")->click();
        });
        button(&window, "Manage stores")->click();
        QString warning;
        const QList<Store> stores = StoreRepository(path).load(&warning);
        QCOMPARE(stores.size(), 1);
        QCOMPARE(stores[0].domain, "my-staging.myshopify.com");
        QCOMPARE(stores[0].secret, "hunter2");
    }
    void exportsAndImports() {
        QTemporaryDir dir;
        const QString path = dir.filePath("moved.shopifystores");
        const StoreRepository here(dir.filePath("here.json")), there(dir.filePath("there.json"));
        Store a;
        a.id = "1"; a.name = "Staging"; a.domain = "staging.myshopify.com"; a.clientId = "cid"; a.secret = "hunter2";

        // Answers each window as it appears. Clicks are queued, because most of them open another window.
        QStringList messages, exportPasswords{"short", "long enough"}, importPasswords{"wrong one", "long enough"};
        QString start;
        QTimer robot;
        connect(&robot, &QTimer::timeout, this, [&] {
            QWidget *w = QApplication::activeModalWidget();
            const auto later = [](QDialog *d) { QTimer::singleShot(0, d, &QDialog::accept); };
            if (auto *files = qobject_cast<QFileDialog *>(w)) {
                files->findChild<QLineEdit *>("fileNameEdit")->setText(path);
                later(files);
            } else if (auto *input = qobject_cast<QInputDialog *>(w)) {
                QCOMPARE(input->textEchoMode(), QLineEdit::Password);
                input->setTextValue(importPasswords.takeFirst());
                later(input);
            } else if (auto *box = qobject_cast<QMessageBox *>(w)) {
                messages << box->text();
                shot(box, QString("9-message-%1").arg(messages.size()));
                later(box);
            } else if (w && w->windowTitle() == "Export stores") {
                if (exportPasswords.size() == 1)
                    shot(w, "8-export");
                const QString password = exportPasswords.takeFirst();
                for (QLineEdit *field : w->findChildren<QLineEdit *>()) {
                    QCOMPARE(field->echoMode(), QLineEdit::Password);
                    field->setText(password);
                }
                button(w, "Choose")->click(); // "short" is refused, so this window stays
            } else if (w && w->windowTitle() == "Manage stores") {
                shot(w, "8-manage-" + start);
                QTimer::singleShot(0, button(w, start.isEmpty() ? "Close" : start), &QPushButton::click);
                start.clear();
            }
        });
        robot.start(60);

        start = "Export";
        StoreDialog first({a}, here, nullptr);
        first.exec();
        QCOMPARE(messages.size(), 1);
        QVERIFY2(messages[0].contains("1 store exported") && messages[0].contains("encrypted"), qPrintable(messages[0]));

        start = "Import";
        StoreDialog second({}, there, nullptr);
        QVERIFY(!button(&second, "Export")->isEnabled());
        second.exec();
        QCOMPARE(messages.size(), 3);
        QVERIFY(messages[1].contains("password is wrong"));
        QCOMPARE(messages[2], "1 store was added.");
        QString warning;
        QCOMPARE(there.load(&warning).value(0).secret, "hunter2");
        QCOMPARE(warning, "");

        importPasswords << "long enough";
        start = "Import";
        StoreDialog again(second.stores(), there, nullptr);
        again.exec();
        QCOMPARE(again.stores().size(), 1);
        QVERIFY(messages.last().contains("already in your list"));
    }
};

int main(int argc, char *argv[]) {
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs); // so the tests can answer the file windows
    QApplication app(argc, argv);
    const QString only = argc > 1 ? argv[1] : "";
    int failed = 0;
    const auto run = [&](const QString &name, QObject &&suite) {
        if (only.isEmpty() || only == name)
            failed += QTest::qExec(&suite, QStringList{argv[0]});
    };
    run("stores", StoreTests());
    run("client", ClientTests());
    run("copier", CopierTests());
    run("window", WindowTests());
    return failed;
}

#include "tests.moc"
