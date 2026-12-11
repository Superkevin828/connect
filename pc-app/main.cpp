#include "mainwindow.h"

#include <QApplication>
#include <QFile>

int main(int argc, char *argv[])
{
    QApplication application(argc, argv);
    QApplication::setApplicationName(QStringLiteral("LinkDrop"));
    QApplication::setApplicationDisplayName(QStringLiteral("LinkDrop"));
    QApplication::setOrganizationName(QStringLiteral("LinkDrop"));

    QFile stylesheet(QStringLiteral(":/style.qss"));
    if (stylesheet.open(QIODevice::ReadOnly | QIODevice::Text))
        application.setStyleSheet(QString::fromUtf8(stylesheet.readAll()));

    MainWindow window;
    window.resize(980, 680);
    window.show();
    return application.exec();
}
