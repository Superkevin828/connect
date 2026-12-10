#include "mainwindow.h"

#include <QApplication>

int main(int argc, char *argv[])
{
    QApplication application(argc, argv);
    QApplication::setApplicationName(QStringLiteral("LinkDrop"));
    QApplication::setApplicationDisplayName(QStringLiteral("LinkDrop"));
    QApplication::setOrganizationName(QStringLiteral("LinkDrop"));

    MainWindow window;
    window.resize(980, 680);
    window.show();
    return application.exec();
}
