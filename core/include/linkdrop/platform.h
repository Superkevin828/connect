#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <functional>

namespace linkdrop {

struct ClipboardData {
    QString text;
    bool sensitive = false;
    bool valid = false;
};

using ClipboardReader = std::function<ClipboardData()>;
using ClipboardWriter = std::function<bool(const QString &)>;
using NotificationActionHandler = std::function<void(const QString &action)>;

ClipboardData readClipboard();
bool writeClipboard(const QString &text);
bool sendDesktopNotification(
    const QString &title, const QString &body,
    const QString &appName = QStringLiteral("LinkDrop"),
    const QStringList &actions = {},
    NotificationActionHandler onAction = {}, bool playSound = true);
bool playNotificationSound();
QPair<bool, QString> lockPc();
bool playFindSound();

class PcRinger : public QObject {
    Q_OBJECT
public:
    explicit PcRinger(QObject *parent = nullptr);
    void start(int durationSeconds = 60);
    void stop();
    bool isActive() const { return timer_.isActive(); }

private:
    QTimer timer_;
    qint64 deadlineMs_ = 0;
};

} // namespace linkdrop
