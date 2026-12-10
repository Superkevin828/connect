#pragma once

#include <QJsonObject>
#include <QMainWindow>

class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QSpinBox;
class QTimer;

namespace linkdrop {
class Engine;
}

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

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
    QSpinBox *ringDurationSpin_ = nullptr;
    QTimer *refreshTimer_ = nullptr;
    QString pendingPairUuid_;
};
