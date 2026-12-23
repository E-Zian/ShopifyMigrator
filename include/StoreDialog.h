#pragma once
#include "ShopifyClient.h"

#include <QDialog>
#include <QThread>

class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;

// Adds or edits one store.
class StoreForm : public QDialog {
    Q_OBJECT
public:
    StoreForm(const Store &store, const QStringList &otherNames, QWidget *parent);
    ~StoreForm() override;
    Store store() const { return m_store; }

private:
    bool readForm(); // shows what is wrong and returns false when the form is incomplete
    void testConnection();
    void showMessage(const QString &text, bool isError);
    void updateFields();

    Store m_store;
    QStringList m_otherNames;
    QFormLayout *m_form;
    QLineEdit *m_name, *m_domain, *m_clientId, *m_secret;
    QComboBox *m_auth;
    QLabel *m_message;
    QPushButton *m_test;
    CancelFlag m_cancel;
    std::unique_ptr<QThread> m_thread;
};

// Lists the saved stores.
class StoreDialog : public QDialog {
    Q_OBJECT
public:
    StoreDialog(const QList<Store> &stores, const StoreRepository &repository, QWidget *parent);
    QList<Store> stores() const { return m_stores; }

private:
    void refresh(int selectRow);
    void edit(int row); // -1 adds a new store
    void remove(int row);
    void exportToFile();
    void importFromFile();
    bool commit(const QList<Store> &stores);

    QList<Store> m_stores;
    const StoreRepository &m_repository;
    QListWidget *m_list;
};
