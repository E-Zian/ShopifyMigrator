#pragma once
#include "ProductCopier.h"

#include <QMainWindow>
#include <QMap>
#include <QThread>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QMenu;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QSpinBox;
class QTreeWidget;
class QTreeWidgetItem;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(StoreRepository repository);
    ~MainWindow() override;

    void setStores(const QList<Store> &stores);

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    void manageStores();
    void storesChanged();
    void loadProducts(bool nextPage);
    void loadTargetLists();
    void loadLocations();
    void loadChannels();
    void showChannels(const QJsonArray &channels);
    QList<SalesChannel> chosenChannels() const;
    void showProducts(const QJsonArray &products);
    void loadThumbnail(const QString &url, QTreeWidgetItem *item);
    void copyProducts();
    void copyFinished(const CopySummary &summary);
    void appendLog(LogLevel level, const QString &text);
    void updateControls();
    const Store *selectedStore(const QComboBox *box) const;
    void startThread(std::function<void()> work);

    // Something listed from the target store while its option is ticked.
    struct TargetList {
        QLabel *status = nullptr;
        CancelFlag cancel;
        int number = 0; // answers to an older load are ignored
    };
    void loadTargetList(TargetList &list, bool wanted, const QStringList &scopes, const char *query, const QString &path,
                        const QString &noun, std::function<void(const QJsonArray &)> show);

    StoreRepository m_repository;
    QList<Store> m_stores;
    QNetworkAccessManager m_images;

    QComboBox *m_from, *m_to;
    QPushButton *m_swap, *m_manage, *m_reload, *m_more, *m_selectAll, *m_clear, *m_copy, *m_stop;
    QLineEdit *m_search;
    QCheckBox *m_update, *m_active, *m_stock, *m_publish;
    QSpinBox *m_quantity; // per variant
    QComboBox *m_location; // in the target store, receives the stock
    QPushButton *m_channelButton;
    QMenu *m_channelMenu;
    QTreeWidget *m_products;
    QLabel *m_listStatus, *m_selectedCount, *m_locationLabel, *m_step;
    QProgressBar *m_progress;
    QPlainTextEdit *m_log;

    QMap<QString, QString> m_selected; // product id -> title; survives searching
    TargetList m_locationList, m_channelList;
    QList<QPair<SalesChannel, bool>> m_channels; // of the target store, and whether it is chosen
    QSet<QString> m_channelNames; // chosen before, so that another target store starts with the same ones
    QString m_loadedStore, m_cursor, m_loadedQuery;
    bool m_loading = false, m_copying = false, m_closeWhenDone = false;
    int m_loadNumber = 0; // answers to an older load are ignored
    CancelFlag m_loadCancel, m_copyCancel;
    QList<QThread *> m_threads;
};
