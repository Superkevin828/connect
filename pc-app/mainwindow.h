#pragma once

#include <QJsonObject>
#include <QMainWindow>

class QCheckBox;
class QCloseEvent;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPlainTextEdit;
class QSpinBox;
class QStackedWidget;
class QSystemTrayIcon;
class QTimer;
class QToolButton;

class MirrorViewer;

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
    void openDeviceDetail(QListWidgetItem *item);
    void showDeviceList();
    void connectCurrentDevice();
    void pairCurrentDevice();
    void forgetCurrentDevice();
    void sendClipboardToCurrent();
    void sendFileToCurrent();
    void ringCurrentDevice();
    void stopRingingCurrent();
    void stopMirrorCurrent();
    void lockCurrentDevice();
    void pairSelected();
    void replySelected();
    void dismissSelected();

private:
    void buildUi();
    void buildTray();
    void showFromTray();
    void quitFromTray();
    void updateCurrentDeviceUi();
    void setDeviceResult(const QString &text);
    QJsonObject deviceStatus(const QString &uuid) const;
    QString selectedUuid(QListWidget *list) const;
    void appendLog(const QString &text);

    linkdrop::Engine *engine_ = nullptr;
    QLabel *identityLabel_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QStackedWidget *devicesStack_ = nullptr;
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
    QLabel *detailDotLabel_ = nullptr;
    QLabel *detailNameLabel_ = nullptr;
    QLabel *detailStatusLabel_ = nullptr;
    QLabel *deviceResultLabel_ = nullptr;
    QToolButton *connectActionButton_ = nullptr;
    QToolButton *pairActionButton_ = nullptr;
    QToolButton *forgetActionButton_ = nullptr;
    QToolButton *clipboardActionButton_ = nullptr;
    QToolButton *fileActionButton_ = nullptr;
    QToolButton *ringActionButton_ = nullptr;
    QToolButton *stopRingActionButton_ = nullptr;
    QToolButton *stopMirrorActionButton_ = nullptr;
    QToolButton *lockActionButton_ = nullptr;
    QSystemTrayIcon *trayIcon_ = nullptr;
    MirrorViewer *mirrorViewer_ = nullptr;
    QTimer *refreshTimer_ = nullptr;
    QString currentDeviceUuid_;
    bool currentDeviceConnected_ = false;
    bool detailStateInitialized_ = false;
    QString pendingPairUuid_;
    bool forceQuit_ = false;
    bool trayNoticeShown_ = false;
};
