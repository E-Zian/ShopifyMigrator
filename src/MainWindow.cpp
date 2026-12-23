#include "MainWindow.h"
#include "Queries.h"
#include "StoreDialog.h"

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QNetworkReply>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QSpinBox>
#include <QSplitter>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QWidgetAction>

namespace {

constexpr int kThumbnail = 56;
enum Column { Title, Status, Variants, Vendor };
enum Role { IdRole = Qt::UserRole, ImageRole };

QString channelNames(const QList<SalesChannel> &channels) {
    QStringList names;
    for (const SalesChannel &channel : channels)
        names << channel.name;
    return names.join(", ");
}

QIcon thumbnail(const QPixmap &image) {
    QPixmap canvas(kThumbnail * 2, kThumbnail * 2); // twice the size, so it stays sharp on scaled displays
    canvas.fill(Qt::transparent);
    QPainter painter(&canvas);
    if (image.isNull()) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(128, 128, 128, 60));
        painter.drawRoundedRect(canvas.rect(), 8, 8);
    } else {
        const QPixmap scaled = image.scaled(canvas.size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
        painter.drawPixmap((canvas.width() - scaled.width()) / 2, (canvas.height() - scaled.height()) / 2, scaled);
    }
    return QIcon(canvas);
}

QString plural(qsizetype count, const QString &noun) {
    return QString("%1 %2%3").arg(count).arg(noun, count == 1 ? "" : "s");
}

} // namespace

MainWindow::MainWindow(StoreRepository repository) : m_repository(std::move(repository)) {
    setWindowTitle("Shopify Migrator");
    resize(980, 760);

    m_from = new QComboBox;
    m_to = new QComboBox;
    m_from->setAccessibleName("Copy from");
    m_to->setAccessibleName("Copy to");
    m_swap = new QPushButton("⇄");
    m_swap->setToolTip("Swap the two stores");
    m_swap->setAccessibleName("Swap the two stores");
    m_manage = new QPushButton("&Manage stores…");
    auto *stores = new QHBoxLayout;
    stores->addWidget(new QLabel("From"));
    stores->addWidget(m_from, 1);
    stores->addWidget(m_swap);
    stores->addWidget(new QLabel("To"));
    stores->addWidget(m_to, 1);
    stores->addWidget(m_manage);

    m_search = new QLineEdit;
    m_search->setPlaceholderText("Search products, or filter: tag:approved, status:draft, vendor:Acme");
    m_search->setAccessibleName("Search products");
    m_search->setClearButtonEnabled(true);
    m_reload = new QPushButton("&Search");
    auto *search = new QHBoxLayout;
    search->addWidget(m_search, 1);
    search->addWidget(m_reload);

    m_products = new QTreeWidget;
    m_products->setHeaderLabels({"Product", "Status", "Variants", "Vendor"});
    m_products->setIconSize({kThumbnail, kThumbnail});
    m_products->setRootIsDecorated(false);
    m_products->setUniformRowHeights(true);
    m_products->setAlternatingRowColors(true);
    m_products->header()->setStretchLastSection(false);
    m_products->header()->setSectionResizeMode(Title, QHeaderView::Stretch);
    m_products->setColumnWidth(Vendor, 160);

    m_listStatus = new QLabel;
    m_selectedCount = new QLabel;
    m_selectedCount->setStyleSheet("font-weight: bold");
    m_selectedCount->setToolTip("Includes selected products that the current search does not show.");
    m_more = new QPushButton("&Load more");
    m_selectAll = new QPushButton("Select all s&hown");
    m_clear = new QPushButton("Clear selec&tion");
    auto *listBar = new QHBoxLayout;
    listBar->addWidget(m_listStatus, 1);
    listBar->addWidget(m_selectedCount);
    listBar->addSpacing(8);
    listBar->addWidget(m_more);
    listBar->addWidget(m_selectAll);
    listBar->addWidget(m_clear);

    m_active = new QCheckBox("Set as &active");
    m_active->setToolTip("Without this, new products are drafts and existing products keep their status.");
    m_update = new QCheckBox("&Update products that already exist in the target store");
    m_stock = new QCheckBox("Set stoc&k of new products to");
    m_quantity = new QSpinBox;
    m_quantity->setRange(0, 1'000'000);
    m_quantity->setValue(1000);
    m_quantity->setGroupSeparatorShown(true);
    m_quantity->setSuffix(" per variant");
    m_quantity->setAccessibleName("Stock for each variant");
    m_locationLabel = new QLabel("at");
    m_location = new QComboBox;
    m_location->setPlaceholderText("Choose a location");
    m_location->setAccessibleName("Location that receives the stock");
    m_location->setMinimumWidth(220);
    m_locationList.status = new QLabel;
    m_locationList.status->setWordWrap(true);
    auto *stock = new QHBoxLayout;
    stock->addWidget(m_stock);
    stock->addWidget(m_quantity);
    stock->addWidget(m_locationLabel);
    stock->addWidget(m_location);
    stock->addWidget(m_locationList.status, 1);

    m_publish = new QCheckBox("Pu&blish to");
    m_publish->setToolTip("Without this, copied products are in no sales channel, so checkout links to them do not work.");
    m_channelMenu = new QMenu(this);
    m_channelButton = new QPushButton;
    m_channelButton->setMenu(m_channelMenu);
    m_channelButton->setAccessibleName("Sales channels to publish to");
    m_channelList.status = new QLabel;
    m_channelList.status->setWordWrap(true);
    auto *publish = new QHBoxLayout;
    publish->addWidget(m_publish);
    publish->addWidget(m_channelButton);
    publish->addWidget(m_channelList.status, 1);

    m_copy = new QPushButton;
    m_copy->setDefault(true);
    m_stop = new QPushButton("St&op");
    auto *actions = new QHBoxLayout;
    actions->addWidget(m_update);
    actions->addSpacing(16);
    actions->addWidget(m_active);
    actions->addStretch();
    actions->addWidget(m_stop);
    actions->addWidget(m_copy);

    m_step = new QLabel;
    m_progress = new QProgressBar;
    m_log = new QPlainTextEdit;
    m_log->setReadOnly(true);
    m_log->setPlaceholderText("What was copied, and anything that needs your attention, appears here.");
    m_log->setAccessibleName("Copy report");

    auto *top = new QWidget;
    auto *topLayout = new QVBoxLayout(top);
    topLayout->addLayout(stores);
    topLayout->addLayout(search);
    topLayout->addWidget(m_products, 1);
    topLayout->addLayout(listBar);
    topLayout->addLayout(stock);
    topLayout->addLayout(publish);
    topLayout->addLayout(actions);
    auto *bottom = new QWidget;
    auto *bottomLayout = new QVBoxLayout(bottom);
    bottomLayout->addWidget(m_step);
    bottomLayout->addWidget(m_progress);
    bottomLayout->addWidget(m_log, 1);
    auto *splitter = new QSplitter(Qt::Vertical);
    splitter->addWidget(top);
    splitter->addWidget(bottom);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 1);
    splitter->setChildrenCollapsible(false);
    setCentralWidget(splitter);

    connect(m_manage, &QPushButton::clicked, this, &MainWindow::manageStores);
    connect(m_from, &QComboBox::currentIndexChanged, this, &MainWindow::storesChanged);
    connect(m_to, &QComboBox::currentIndexChanged, this, &MainWindow::loadTargetLists);
    connect(m_stock, &QCheckBox::toggled, this, &MainWindow::loadLocations);
    connect(m_publish, &QCheckBox::toggled, this, &MainWindow::loadChannels);
    connect(m_location, &QComboBox::currentIndexChanged, this, &MainWindow::updateControls);
    connect(m_swap, &QPushButton::clicked, this, [this] {
        const int from = m_from->currentIndex(), to = m_to->currentIndex();
        m_to->setCurrentIndex(from);
        m_from->setCurrentIndex(to);
    });
    connect(m_reload, &QPushButton::clicked, this, [this] { loadProducts(false); });
    connect(m_search, &QLineEdit::returnPressed, this, [this] { loadProducts(false); });
    connect(m_more, &QPushButton::clicked, this, [this] { loadProducts(true); });
    connect(m_selectAll, &QPushButton::clicked, this, [this] {
        for (int i = 0; i < m_products->topLevelItemCount(); ++i)
            m_products->topLevelItem(i)->setCheckState(Title, Qt::Checked);
    });
    connect(m_clear, &QPushButton::clicked, this, [this] {
        for (int i = 0; i < m_products->topLevelItemCount(); ++i)
            m_products->topLevelItem(i)->setCheckState(Title, Qt::Unchecked);
        m_selected.clear();
        updateControls();
    });
    connect(m_products, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem *item, int column) {
        if (column != Title)
            return;
        const QString id = item->data(Title, IdRole).toString();
        if (item->checkState(Title) == Qt::Checked)
            m_selected[id] = item->text(Title);
        else
            m_selected.remove(id);
        updateControls();
    });
    connect(m_copy, &QPushButton::clicked, this, &MainWindow::copyProducts);
    connect(m_stop, &QPushButton::clicked, this, [this] {
        *m_copyCancel = true;
        m_stop->setEnabled(false);
        m_step->setText("Stopping after the current step…");
    });

    QString warning;
    setStores(m_repository.load(&warning));
    if (!warning.isEmpty())
        appendLog(LogLevel::Warning, warning);
}

MainWindow::~MainWindow() {
    if (m_loadCancel)
        *m_loadCancel = true;
    for (const TargetList *list : {&m_locationList, &m_channelList})
        if (list->cancel)
            *list->cancel = true;
    if (m_copyCancel)
        *m_copyCancel = true;
    for (QThread *thread : std::as_const(m_threads)) {
        thread->wait();
        delete thread;
    }
    // Pending image replies must not call back into a half-destroyed window.
    for (QNetworkReply *reply : m_images.findChildren<QNetworkReply *>())
        reply->disconnect();
}

void MainWindow::startThread(std::function<void()> work) {
    QThread *thread = QThread::create(std::move(work));
    m_threads << thread;
    connect(thread, &QThread::finished, this, [this, thread] {
        m_threads.removeOne(thread);
        thread->deleteLater();
    });
    thread->start();
}

const Store *MainWindow::selectedStore(const QComboBox *box) const {
    const QString id = box->currentData().toString();
    for (const Store &store : m_stores)
        if (store.id == id)
            return &store;
    return nullptr;
}

void MainWindow::setStores(const QList<Store> &stores) {
    const QString from = m_from->currentData().toString(), to = m_to->currentData().toString();
    m_stores = stores;
    for (QComboBox *box : {m_from, m_to}) {
        const QSignalBlocker blocker(box);
        box->clear();
        for (const Store &store : stores)
            box->addItem(store.name, store.id);
    }
    {
        const QSignalBlocker a(m_from), b(m_to);
        m_from->setCurrentIndex(std::max(0, m_from->findData(from)));
        const int previous = m_to->findData(to);
        m_to->setCurrentIndex(previous >= 0 ? previous : std::min<int>(1, int(stores.size()) - 1));
    }
    storesChanged();
    loadTargetLists();
}

void MainWindow::manageStores() {
    StoreDialog dialog(m_stores, m_repository, this);
    dialog.exec();
    m_loadedStore.clear(); // the address or secret may have changed
    setStores(dialog.stores());
}

void MainWindow::storesChanged() {
    const Store *from = selectedStore(m_from);
    if (from && from->id == m_loadedStore)
        return updateControls();
    m_selected.clear();
    m_products->clear();
    m_loadedStore.clear();
    m_cursor.clear();
    if (from) {
        loadProducts(false);
    } else {
        ++m_loadNumber;
        m_loading = false;
        m_listStatus->setText("Add your stores with Manage stores to begin.");
    }
    updateControls();
}

void MainWindow::loadProducts(bool nextPage) {
    const Store *from = selectedStore(m_from);
    if (!from)
        return;
    if (m_loadCancel)
        *m_loadCancel = true;
    m_loadCancel = std::make_shared<std::atomic<bool>>(false);
    m_loadedStore = from->id;
    m_loading = true;
    if (!nextPage) {
        m_loadedQuery = m_search->text().trimmed();
        m_cursor.clear();
        m_products->clear();
    }
    m_listStatus->setText("Loading products…");
    updateControls();

    QJsonObject variables{{"query", m_loadedQuery}};
    if (!m_cursor.isEmpty())
        variables["after"] = m_cursor;
    startThread([this, store = *from, variables, cancel = m_loadCancel, number = ++m_loadNumber] {
        QJsonObject products;
        QString error;
        try {
            products = ShopifyClient(store, cancel).run(kProductList, variables)["products"].toObject();
            if (products.isEmpty())
                error = store.name + ": this app may not read products. It needs the read_products permission.";
        } catch (const ApiError &e) {
            error = e.text();
        } catch (const Cancelled &) {
            return;
        }
        QMetaObject::invokeMethod(this, [this, products, error, number] {
            if (number != m_loadNumber)
                return;
            m_loading = false;
            if (error.isEmpty()) {
                m_cursor = at(products, "pageInfo.hasNextPage").toBool() ? at(products, "pageInfo.endCursor").toString() : QString();
                showProducts(products["nodes"].toArray());
                const int count = m_products->topLevelItemCount();
                m_listStatus->setText(count == 0 ? "No products found."
                                                 : plural(count, "product") + " shown" + (m_cursor.isEmpty() ? "." : ", more available."));
            } else {
                m_listStatus->setText("Products could not be loaded. See the report below.");
                appendLog(LogLevel::Error, error);
            }
            updateControls();
        });
    });
}

void MainWindow::loadTargetLists() {
    loadLocations();
    loadChannels();
}

void MainWindow::loadTargetList(TargetList &list, bool wanted, const QStringList &scopes, const char *query, const QString &path,
                                const QString &noun, std::function<void(const QJsonArray &)> show) {
    if (list.cancel)
        *list.cancel = true;
    const int number = ++list.number;
    list.status->clear();
    const Store *to = selectedStore(m_to);
    if (!wanted || !to)
        return;
    list.status->setText("Loading " + noun + "s…");
    list.cancel = std::make_shared<std::atomic<bool>>(false);
    startThread([this, &list, store = *to, cancel = list.cancel, number, scopes, query, path, noun, show] {
        QJsonArray items;
        QString problem;
        try {
            ShopifyClient client(store, cancel);
            const QStringList missing = missingScopes(client.run(kShopInfo), scopes);
            if (missing.isEmpty())
                items = client.runAll(query, {}, path);
            else
                problem = store.name + " needs this permission first: " + missing.join(", ");
        } catch (const ApiError &e) {
            problem = e.text();
        } catch (const Cancelled &) {
            return;
        }
        if (problem.isEmpty() && items.isEmpty())
            problem = store.name + " has no active " + noun + ".";
        QMetaObject::invokeMethod(this, [this, &list, items, problem, number, show] {
            if (number != list.number)
                return;
            list.status->setText(problem);
            show(items);
            updateControls();
        });
    });
}

void MainWindow::loadLocations() {
    m_location->clear();
    loadTargetList(m_locationList, m_stock->isChecked(), kStockScopes, kLocations, "locations", "location", [this](const QJsonArray &locations) {
        for (const QJsonValue &location : locations)
            m_location->addItem(location["name"].toString(), location["id"].toString());
        m_location->setCurrentIndex(locations.size() == 1 ? 0 : -1); // with several, the user decides
    });
    updateControls();
}

void MainWindow::loadChannels() {
    showChannels({});
    loadTargetList(m_channelList, m_publish->isChecked(), kPublishScopes, kChannels, "publications", "sales channel",
                   [this](const QJsonArray &channels) { showChannels(channels); });
    updateControls();
}

void MainWindow::showChannels(const QJsonArray &channels) {
    m_channels.clear();
    m_channelMenu->clear();
    for (const QJsonValue &channel : channels) {
        const QString name = channel["name"].toString();
        const auto index = m_channels.size();
        m_channels.append({{channel["id"].toString(), name}, m_channelNames.contains(name)});
        // Check boxes instead of plain menu entries, which would close the menu after every click.
        auto *box = new QCheckBox(QString(name).replace('&', "&&"));
        box->setContentsMargins(8, 4, 8, 4);
        box->setChecked(m_channels[index].second);
        connect(box, &QCheckBox::toggled, this, [this, index, name](bool chosen) {
            m_channels[index].second = chosen;
            if (chosen)
                m_channelNames.insert(name);
            else
                m_channelNames.remove(name);
            updateControls();
        });
        auto *entry = new QWidgetAction(m_channelMenu);
        entry->setDefaultWidget(box);
        m_channelMenu->addAction(entry);
    }
}

QList<SalesChannel> MainWindow::chosenChannels() const {
    QList<SalesChannel> result;
    for (const auto &[channel, chosen] : m_channels)
        if (chosen)
            result << channel;
    return result;
}

void MainWindow::showProducts(const QJsonArray &products) {
    const QSignalBlocker blocker(m_products);
    static const QMap<QString, QString> statuses{
        {"ACTIVE", "Active"}, {"DRAFT", "Draft"}, {"ARCHIVED", "Archived"}, {"UNLISTED", "Unlisted"}};
    const QIcon placeholder = thumbnail({});
    for (const QJsonValue &p : products) {
        const QString id = p["id"].toString(), status = p["status"].toString();
        auto *item = new QTreeWidgetItem(m_products);
        item->setText(Title, p["title"].toString());
        item->setToolTip(Title, p["handle"].toString());
        item->setText(Status, statuses.value(status, status));
        item->setText(Variants, QString::number(at(p, "variantsCount.count").toInt()));
        item->setText(Vendor, p["vendor"].toString());
        item->setData(Title, IdRole, id);
        item->setCheckState(Title, m_selected.contains(id) ? Qt::Checked : Qt::Unchecked);
        item->setIcon(Title, placeholder);
        if (const QString url = at(p, "featuredMedia.preview.image.url").toString(); !url.isEmpty())
            loadThumbnail(url, item);
    }
}

void MainWindow::loadThumbnail(const QString &url, QTreeWidgetItem *item) {
    const QString id = item->data(Title, IdRole).toString();
    QNetworkReply *reply = m_images.get(QNetworkRequest(QUrl(url)));
    connect(reply, &QNetworkReply::finished, this, [this, reply, id] {
        reply->deleteLater();
        QPixmap image;
        if (reply->error() != QNetworkReply::NoError || !image.loadFromData(reply->readAll()))
            return; // the placeholder stays
        const QSignalBlocker blocker(m_products);
        // Look the row up again, because the list may have been reloaded meanwhile.
        for (int i = 0; i < m_products->topLevelItemCount(); ++i)
            if (QTreeWidgetItem *row = m_products->topLevelItem(i); row->data(Title, IdRole).toString() == id)
                row->setIcon(Title, thumbnail(image));
        m_products->viewport()->update();
    });
}

void MainWindow::copyProducts() {
    const Store *from = selectedStore(m_from), *to = selectedStore(m_to);
    if (!from || !to || m_selected.isEmpty())
        return;
    const bool update = m_update->isChecked();
    const CopyOptions options{.updateExisting = update,
                              .setActive = m_active->isChecked(),
                              .stockLocationId = m_stock->isChecked() ? m_location->currentData().toString() : QString(),
                              .stockQuantity = m_quantity->value(),
                              .channels = chosenChannels()};
    QMessageBox confirm(QMessageBox::Question, "Copy products",
                        "Copy " + plural(m_selected.size(), "product") + " from " + from->name + " to " + to->name + "?",
                        QMessageBox::Cancel, this);
    const QString arrival = options.setActive ? "New products are set as active, not draft." : "New products arrive as drafts.";
    QString details = arrival + (update
        ? "\n\nProducts that already exist in " + to->name + " are overwritten. Variants and "
          "images that are not in " + from->name + " are removed from them. " + (options.setActive ? QString("They are set as active too, even if they are drafts or archived now. Their stock")
                                                         : QString("Their status and stock")) + ", and metafields and "
          "collections that only " + to->name + " has, are kept."
        : " Products that already exist in " + to->name + " are skipped.");
    if (!options.stockLocationId.isEmpty())
        details += "\n\nEvery variant of a new product gets a stock of " + locale().toString(options.stockQuantity) + " at "
                   + m_location->currentText() + ".";
    if (!options.channels.isEmpty()) {
        details += "\n\nThe copied products are published to " + channelNames(options.channels) + ".";
        if (!options.setActive)
            details += " Drafts only become available there once you set them as active.";
    }
    confirm.setInformativeText(details);
    QPushButton *start = confirm.addButton(update ? "Copy and update" : "Copy", QMessageBox::AcceptRole);
    if (update)
        confirm.setDefaultButton(QMessageBox::Cancel);
    else
        confirm.setDefaultButton(start);
    confirm.exec();
    if (confirm.clickedButton() != start)
        return;

    m_copying = true;
    m_copyCancel = std::make_shared<std::atomic<bool>>(false);
    m_log->clear();
    m_progress->setRange(0, int(m_selected.size()));
    m_progress->setValue(0);
    updateControls();
    startThread([this, source = *from, target = *to, ids = m_selected.keys(), options, cancel = m_copyCancel] {
        ShopifyClient sourceClient(source, cancel), targetClient(target, cancel);
        ProductCopier copier(sourceClient, targetClient, options);
        copier.onLog = [this](LogLevel level, const QString &text) {
            QMetaObject::invokeMethod(this, [this, level, text] { appendLog(level, text); });
        };
        copier.onProgress = [this, cancel](int done, const QString &step) {
            QMetaObject::invokeMethod(this, [this, cancel, done, step] {
                m_progress->setValue(done);
                if (!*cancel)
                    m_step->setText(step);
            });
        };
        const CopySummary summary = copier.run(ids);
        QMetaObject::invokeMethod(this, [this, summary] { copyFinished(summary); });
    });
}

void MainWindow::copyFinished(const CopySummary &s) {
    m_copying = false;
    m_progress->setValue(m_progress->maximum() - s.notStarted);
    QStringList parts{QString("%1 copied").arg(s.created)};
    const auto add = [&](int count, const QString &word) {
        if (count > 0)
            parts << QString("%1 %2").arg(count).arg(word);
    };
    add(s.updated, "updated");
    add(s.skipped, "skipped");
    add(s.failed, "failed");
    add(s.notStarted, "not started");
    if (s.warnings > 0)
        parts << plural(s.warnings, "warning");
    m_step->setText("Finished: " + parts.join(", ") + ".");
    updateControls();
    if (m_closeWhenDone)
        close();
}

void MainWindow::appendLog(LogLevel level, const QString &text) {
    static const QMap<LogLevel, QString> prefix{{LogLevel::Info, "•  "}, {LogLevel::Success, "✓  "},
                                                {LogLevel::Warning, "⚠  Check: "}, {LogLevel::Error, "✕  Error: "}};
    m_log->appendPlainText(prefix[level] + text);
}

void MainWindow::updateControls() {
    const Store *from = selectedStore(m_from), *to = selectedStore(m_to);
    const bool sameShop = from && to && from->domain == to->domain;
    const bool idle = !m_copying;
    for (QWidget *w : std::initializer_list<QWidget *>{m_from, m_to, m_swap, m_manage, m_products, m_update, m_active, m_stock, m_publish})
        w->setEnabled(idle);
    m_search->setEnabled(idle && from);
    m_reload->setEnabled(idle && from);
    m_more->setVisible(!m_cursor.isEmpty());
    m_more->setEnabled(idle && !m_loading);
    m_selectAll->setEnabled(idle && m_products->topLevelItemCount() > 0);
    m_clear->setEnabled(idle && !m_selected.isEmpty());
    m_selectedCount->setVisible(from);
    m_selectedCount->setText(plural(m_selected.size(), "product") + " selected");
    m_quantity->setEnabled(idle && m_stock->isChecked());
    m_locationLabel->setVisible(m_stock->isChecked());
    m_location->setVisible(m_stock->isChecked());
    m_location->setEnabled(idle && m_location->count() > 0);
    const QList<SalesChannel> channels = chosenChannels();
    const bool publishReady = !m_publish->isChecked() || !channels.isEmpty();
    m_channelButton->setVisible(m_publish->isChecked());
    m_channelButton->setEnabled(idle && !m_channels.isEmpty());
    m_channelButton->setText(channels.isEmpty() ? "Choose sales channels" : channels.size() > 3 ? plural(channels.size(), "sales channel")
                                                                                              : channelNames(channels).replace('&', "&&"));
    const bool stockReady = !m_stock->isChecked() || m_location->currentIndex() >= 0;
    m_copy->setEnabled(idle && from && to && !sameShop && stockReady && publishReady && !m_selected.isEmpty());
    m_copy->setText(m_selected.isEmpty() ? "Copy products" : "Copy " + plural(m_selected.size(), "product"));
    m_copy->setToolTip(sameShop ? "Choose two different stores." : !stockReady ? "Choose the location that receives the stock."
                       : !publishReady ? "Choose the sales channels to publish to." : "");
    m_stop->setVisible(m_copying);
    m_stop->setEnabled(m_copying);
    m_progress->setVisible(m_copying);
    if (idle && sameShop)
        m_step->setText("Choose two different stores to copy between.");
    else if (idle && !m_step->text().startsWith("Finished"))
        m_step->clear();
}

void MainWindow::closeEvent(QCloseEvent *event) {
    if (!m_copying)
        return event->accept();
    event->ignore();
    if (m_closeWhenDone)
        return;
    if (QMessageBox::question(this, "Copy in progress", "Stop copying and close?\nThe current step finishes first.") != QMessageBox::Yes)
        return;
    if (!m_copying) { // it finished while the question was open
        close();
        return;
    }
    m_closeWhenDone = true;
    m_stop->click();
}
