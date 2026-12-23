#include "MainWindow.h"

#include <QApplication>
#include <QStandardPaths>

int main(int argc, char *argv[]) {
    QApplication app(argc, argv);
    QApplication::setApplicationName("ShopifyMigrator");
    MainWindow window(StoreRepository(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/stores.json"));
    window.show();
    return QApplication::exec();
}
