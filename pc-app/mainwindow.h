#pragma once

#include <QJsonObject>
#include <QMainWindow>

class QCheckBox;
class QCloseEvent;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QSpinBox;
class QSystemTrayIcon;
class QTimer;

namespace linkdrop {
class Engine;
}

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

protected:
    void closeEvent(QCloseEvent *event) override;

private slots:
    void onEvent(const QString &name, const QJsonObject &data);
    void refreshDevices();
    void refreshMessages();
    void connectSelected();
    void pairSelected();
    void forgetSelected();
    void sendClipboard();
    void sendFile();
    void ringSelected();
    void stopRingingSelected();
    void lockSelected();
    void replySelected();
    void dismissSelected();

private:
    void buildUi();
    void buildTray();
    void showFromTray();
    void quitFromTray();
    QString selectedUuid(QListWidget *list) const;
    void appendLog(const QString &text);

    linkdrop::Engine *engine_ = nullptr;
    QLabel *identityLabel_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QListWidget *pairedList_ = nullptr;
    QListWidget *discoveredList_ = nullptr;
    QListWidget *messageList_ = nullptr;
    QLineEdit *replyEdit_ = nullptr;
    QPlainTextEdit *log_ = nullptr;
    QCheckBox *clipboardCheck_ = nullptr;
    QCheckBox *desktopNotifyCheck_ = nullptr;
    QCheckBox *notificationSoundCheck_ = nullptr;
    QCheckBox *closeToTrayCheck_ = nullptr;
    QSpinBox *ringDurationSpin_ = nullptr;
    QSystemTrayIcon *trayIcon_ = nullptr;
    QTimer *refreshTimer_ = nullptr;
    QString pendingPairUuid_;
    bool forceQuit_ = false;
    bool trayNoticeShown_ = false;
};
