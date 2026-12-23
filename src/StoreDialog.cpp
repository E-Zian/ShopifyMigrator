#include "StoreDialog.h"
#include "Queries.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>

namespace {

const QString kFileFilter = "Shopify Migrator stores (*.shopifystores)";
constexpr int kMinPassword = 8;

QString describeAccess(const QJsonObject &data) {
    const QStringList from = missingScopes(data, {"read_products", "read_files", "read_metaobjects", "read_metaobject_definitions", "read_content"});
    const QStringList to = missingScopes(data, {"write_products", "write_files", "read_metaobjects", "read_metaobject_definitions", "read_content"});
    QString text = "Connected to " + at(data, "shop.name").toString() + ".";
    text += from.isEmpty() ? "\nReady to copy from." : "\nTo copy from it, add: " + from.join(", ");
    text += to.isEmpty() ? "\nReady to copy to." : "\nTo copy to it, add: " + to.join(", ");
    if (const QStringList stock = missingScopes(data, kStockScopes); !stock.isEmpty())
        text += "\nOnly to set stock in it, also add: " + stock.join(", ");
    if (const QStringList publish = missingScopes(data, kPublishScopes); !publish.isEmpty())
        text += "\nOnly to publish to its sales channels, also add: " + publish.join(", ");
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
    auto *import = new QPushButton("&Import…");
    auto *exportButton = new QPushButton("E&xport…");
    auto *close = new QPushButton("&Close");

    auto *side = new QVBoxLayout;
    side->addWidget(add);
    side->addWidget(change);
    side->addWidget(removeButton);
    side->addSpacing(12);
    side->addWidget(import);
    side->addWidget(exportButton);
    side->addStretch();
    side->addWidget(close);
    auto *layout = new QHBoxLayout(this);
    layout->addWidget(m_list, 1);
    layout->addLayout(side);

    const auto updateButtons = [=, this] {
        change->setEnabled(m_list->currentRow() >= 0);
        removeButton->setEnabled(m_list->currentRow() >= 0);
        exportButton->setEnabled(!m_stores.isEmpty());
    };
    connect(m_list, &QListWidget::currentRowChanged, this, updateButtons);
    connect(m_list, &QListWidget::itemActivated, this, [this] { edit(m_list->currentRow()); });
    connect(add, &QPushButton::clicked, this, [this] { edit(-1); });
    connect(change, &QPushButton::clicked, this, [this] { edit(m_list->currentRow()); });
    connect(removeButton, &QPushButton::clicked, this, [this] { remove(m_list->currentRow()); });
    connect(import, &QPushButton::clicked, this, &StoreDialog::importFromFile);
    connect(exportButton, &QPushButton::clicked, this, &StoreDialog::exportToFile);
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    refresh(0);
    updateButtons();
}

void StoreDialog::refresh(int selectRow) {
    m_list->clear();
    for (const Store &s : std::as_const(m_stores))
        m_list->addItem(s.name + "\n" + s.domain + (s.secret.isEmpty() ? " (secret missing)" : ""));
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

void StoreDialog::exportToFile() {
    QDialog form(this);
    form.setWindowTitle("Export stores");
    auto *about = new QLabel("With a password, the secrets are included and encrypted.\n"
                             "Whoever has both the file and the password can change your stores.\n\n"
                             "Leave it empty to export without the secrets.");
    auto *password = new QLineEdit, *repeat = new QLineEdit;
    password->setEchoMode(QLineEdit::Password);
    repeat->setEchoMode(QLineEdit::Password);
    auto *problem = new QLabel;
    problem->hide();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    buttons->addButton("Choose file…", QDialogButtonBox::AcceptRole);
    auto *layout = new QFormLayout(&form);
    layout->addRow(about);
    layout->addRow("&Password", password);
    layout->addRow("&Repeat password", repeat);
    layout->addRow(problem);
    layout->addRow(buttons);
    password->setFocus();
    connect(buttons, &QDialogButtonBox::rejected, &form, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &form, [&] {
        if (password->text() == repeat->text() && (password->text().isEmpty() || password->text().size() >= kMinPassword))
            return form.accept();
        problem->setText(password->text() != repeat->text()
                             ? QString("Problem: the two passwords are different.")
                             : QString("Problem: use at least %1 characters, or leave it empty.").arg(kMinPassword));
        problem->show();
    });
    if (form.exec() != QDialog::Accepted)
        return;

    const QString folder = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString path = QFileDialog::getSaveFileName(this, "Export stores", folder + "/My stores.shopifystores", kFileFilter);
    if (path.isEmpty())
        return;
    const QByteArray content = exportStores(m_stores, password->text());
    if (content.isEmpty()) {
        QMessageBox::warning(this, "Not exported", "Windows could not encrypt the stores.");
        return;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(content) < 0 || !file.commit()) {
        QMessageBox::warning(this, "Not exported", "The file could not be saved: " + file.errorString());
        return;
    }
    QStringList missing;
    for (const Store &s : std::as_const(m_stores))
        if (s.secret.isEmpty())
            missing << s.name;
    QString text = QString("%1 exported to %2.\n\n").arg(m_stores.size() == 1 ? "1 store" : QString("%1 stores").arg(m_stores.size()),
                                                         QDir::toNativeSeparators(path));
    text += password->text().isEmpty() ? "The secrets are not in the file." : "The secrets are in the file, encrypted with your password.";
    if (!password->text().isEmpty() && !missing.isEmpty())
        text += " These had no secret to export: " + missing.join(", ") + ".";
    QMessageBox::information(this, "Exported", text);
}

void StoreDialog::importFromFile() {
    const QString folder = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString path = QFileDialog::getOpenFileName(this, "Import stores", folder, kFileFilter);
    if (path.isEmpty())
        return;
    QFile source(path);
    if (!source.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(this, "Not imported", "The file could not be read: " + source.errorString());
        return;
    }
    QString error;
    const QJsonObject file = openStoreFile(source.read(1 << 20), &error); // real files are a few KB
    const bool encrypted = file.contains("encrypted");
    QList<Store> imported;
    while (error.isEmpty() && imported.isEmpty()) {
        QString password;
        if (encrypted) {
            bool ok = false;
            password = QInputDialog::getText(this, "Import stores", "Password of this file:", QLineEdit::Password, {}, &ok);
            if (!ok)
                return;
        }
        imported = importStores(file, password, &error);
        if (encrypted && !error.isEmpty()) {
            QMessageBox::warning(this, "Not imported", error);
            error.clear(); // ask again; Cancel ends it
        }
    }
    if (!error.isEmpty()) {
        QMessageBox::warning(this, "Not imported", error);
        return;
    }

    QList<Store> stores = m_stores;
    const int added = addMissingStores(stores, imported);
    if (added > 0) {
        if (!commit(stores))
            return;
        refresh(int(stores.size()) - added);
    }
    QString text = added == 1 ? "1 store was added." : QString("%1 stores were added.").arg(added);
    if (const int kept = int(imported.size()) - added; kept > 0)
        text += QString("\n\n%1 already in your list, so nothing was changed for %2.").arg(kept == 1 ? "1 store was" : QString("%1 stores were").arg(kept),
                                                                                         kept == 1 ? "it" : "them");
    if (std::any_of(stores.cend() - added, stores.cend(), [](const Store &s) { return s.secret.isEmpty(); }))
        text += "\n\nStores marked \"secret missing\" need their secret before you can use them. Select one and press Edit.";
    QMessageBox::information(this, "Imported", text);
}
