#include "StoreDialog.h"
#include "Queries.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QUuid>

namespace {

QString describeAccess(const QJsonObject &data) {
    const QStringList from = missingScopes(data, {"read_products", "read_files", "read_metaobjects", "read_metaobject_definitions", "read_content"});
    const QStringList to = missingScopes(data, {"write_products", "write_files", "read_metaobjects", "read_metaobject_definitions", "read_content"});
    QString text = "Connected to " + at(data, "shop.name").toString() + ".";
    text += from.isEmpty() ? "\nReady to copy from." : "\nTo copy from it, add: " + from.join(", ");
    text += to.isEmpty() ? "\nReady to copy to." : "\nTo copy to it, add: " + to.join(", ");
    if (const QStringList stock = missingScopes(data, kStockScopes); !stock.isEmpty())
        text += "\nOnly to set stock in it, also add: " + stock.join(", ");
    return text;
}

} // namespace

StoreForm::StoreForm(const Store &store, const QStringList &otherNames, QWidget *parent)
    : QDialog(parent), m_store(store), m_otherNames(otherNames), m_cancel(std::make_shared<std::atomic<bool>>(false)) {
    const bool isNew = store.id.isEmpty();
    setWindowTitle(isNew ? "Add store" : "Edit store");
    setMinimumWidth(500);

    m_name = new QLineEdit(store.name);
    m_name->setPlaceholderText("Staging");
    m_domain = new QLineEdit(store.domain);
    m_domain->setPlaceholderText("your-store.myshopify.com");
    m_auth = new QComboBox;
    m_auth->addItem("Client ID and secret (Dev Dashboard app)");
    m_auth->addItem("Access token (older custom app, shpat_…)");
    m_auth->setCurrentIndex(store.auth == Store::Auth::AccessToken ? 1 : 0);
    m_clientId = new QLineEdit(store.clientId);
    m_secret = new QLineEdit;
    m_secret->setEchoMode(QLineEdit::Password);
    m_message = new QLabel;
    m_message->setWordWrap(true);
    m_message->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_message->hide();

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    m_test = buttons->addButton("Test connection", QDialogButtonBox::ActionRole);

    m_form = new QFormLayout(this);
    m_form->addRow("&Name", m_name);
    m_form->addRow("Store &address", m_domain);
    m_form->addRow("Sign in &with", m_auth);
    m_form->addRow("Client &ID", m_clientId);
    m_form->addRow("&Secret", m_secret);
    m_form->addRow(m_message);
    m_form->addRow(buttons);
    updateFields();

    connect(m_auth, &QComboBox::currentIndexChanged, this, &StoreForm::updateFields);
    connect(m_test, &QPushButton::clicked, this, &StoreForm::testConnection);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        if (readForm())
            accept();
    });
}

StoreForm::~StoreForm() {
    *m_cancel = true;
    if (m_thread)
        m_thread->wait();
}

void StoreForm::updateFields() {
    const bool token = m_auth->currentIndex() == 1;
    m_form->setRowVisible(m_clientId, !token);
    static_cast<QLabel *>(m_form->labelForField(m_secret))->setText(token ? "Access &token" : "Client &secret");
    const bool keepsSaved = !m_store.secret.isEmpty() && token == (m_store.auth == Store::Auth::AccessToken);
    m_secret->setPlaceholderText(keepsSaved ? "Saved. Leave empty to keep it" : "");
}

void StoreForm::showMessage(const QString &text, bool isError) {
    m_message->setText(isError ? "Problem: " + text : text);
    m_message->show();
}

bool StoreForm::readForm() {
    Store s = m_store;
    s.name = m_name->text().trimmed();
    s.domain = normalizeDomain(m_domain->text());
    s.auth = m_auth->currentIndex() == 1 ? Store::Auth::AccessToken : Store::Auth::ClientCredentials;
    s.clientId = s.auth == Store::Auth::ClientCredentials ? m_clientId->text().trimmed() : QString();
    const QString typed = m_secret->text().trimmed();
    if (!typed.isEmpty())
        s.secret = typed;
    else if (s.auth != m_store.auth)
        s.secret.clear();

    const auto fail = [this](const QString &text, QWidget *field) {
        showMessage(text, true);
        field->setFocus();
        return false;
    };
    if (s.name.isEmpty())
        return fail("give the store a name.", m_name);
    if (m_otherNames.contains(s.name, Qt::CaseInsensitive))
        return fail("another store already has this name.", m_name);
    if (s.domain.isEmpty())
        return fail("use the store's myshopify.com address, for example your-store.myshopify.com.", m_domain);
    if (s.auth == Store::Auth::ClientCredentials && s.clientId.isEmpty())
        return fail("enter the Client ID.", m_clientId);
    if (s.secret.isEmpty())
        return fail(s.auth == Store::Auth::AccessToken ? "enter the access token." : "enter the client secret.", m_secret);
    m_store = s;
    return true;
}

void StoreForm::testConnection() {
    const Store before = m_store;
    if (!readForm())
        return;
    const Store store = std::exchange(m_store, before); // testing must not change what Cancel keeps
    m_test->setEnabled(false);
    showMessage("Connecting…", false);
    m_thread.reset(QThread::create([this, store, cancel = m_cancel] {
        QString text;
        bool failed = false;
        try {
            text = describeAccess(ShopifyClient(store, cancel).run(kShopInfo));
        } catch (const ApiError &e) {
            text = e.text();
            failed = true;
        } catch (const Cancelled &) {
            return;
        }
        QMetaObject::invokeMethod(this, [this, text, failed] {
            m_thread->wait();
            m_test->setEnabled(true);
            showMessage(text, failed);
        });
    }));
    m_thread->start();
}

StoreDialog::StoreDialog(const QList<Store> &stores, const StoreRepository &repository, QWidget *parent)
    : QDialog(parent), m_stores(stores), m_repository(repository) {
    setWindowTitle("Manage stores");
    resize(480, 320);
    m_list = new QListWidget;
    auto *add = new QPushButton("&Add store…");
    auto *change = new QPushButton("&Edit…");
    auto *removeButton = new QPushButton("&Remove…");
    auto *close = new QPushButton("&Close");

    auto *side = new QVBoxLayout;
    side->addWidget(add);
    side->addWidget(change);
    side->addWidget(removeButton);
    side->addStretch();
    side->addWidget(close);
    auto *layout = new QHBoxLayout(this);
    layout->addWidget(m_list, 1);
    layout->addLayout(side);

    const auto updateButtons = [=, this] {
        change->setEnabled(m_list->currentRow() >= 0);
        removeButton->setEnabled(m_list->currentRow() >= 0);
    };
    connect(m_list, &QListWidget::currentRowChanged, this, updateButtons);
    connect(m_list, &QListWidget::itemActivated, this, [this] { edit(m_list->currentRow()); });
    connect(add, &QPushButton::clicked, this, [this] { edit(-1); });
    connect(change, &QPushButton::clicked, this, [this] { edit(m_list->currentRow()); });
    connect(removeButton, &QPushButton::clicked, this, [this] { remove(m_list->currentRow()); });
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    refresh(0);
    updateButtons();
}

void StoreDialog::refresh(int selectRow) {
    m_list->clear();
    for (const Store &s : std::as_const(m_stores))
        m_list->addItem(s.name + "\n" + s.domain);
    m_list->setCurrentRow(std::min<int>(selectRow, m_stores.size() - 1));
}

bool StoreDialog::commit(const QList<Store> &stores) {
    QString error;
    if (!m_repository.save(stores, &error)) {
        QMessageBox::warning(this, "Not saved", error);
        return false;
    }
    m_stores = stores;
    return true;
}

void StoreDialog::edit(int row) {
    QStringList otherNames;
    for (int i = 0; i < m_stores.size(); ++i)
        if (i != row)
            otherNames << m_stores[i].name;
    StoreForm form(row < 0 ? Store() : m_stores[row], otherNames, this);
    if (form.exec() != QDialog::Accepted)
        return;
    Store store = form.store();
    QList<Store> stores = m_stores;
    if (row < 0) {
        store.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        stores << store;
    } else {
        stores[row] = store;
    }
    if (commit(stores))
        refresh(row < 0 ? int(stores.size()) - 1 : row);
}

void StoreDialog::remove(int row) {
    if (QMessageBox::question(this, "Remove store", "Remove " + m_stores[row].name
                              + " and its saved secret from this app?\nNothing changes in Shopify.") != QMessageBox::Yes)
        return;
    QList<Store> stores = m_stores;
    stores.removeAt(row);
    if (commit(stores))
        refresh(row);
}
