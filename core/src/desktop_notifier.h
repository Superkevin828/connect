#pragma once

#include <QHash>
#include <QObject>

#include <functional>

namespace linkdrop {

class DesktopNotificationRouter : public QObject {
    Q_OBJECT
public:
    using ActionHandler = std::function<void(const QString &action)>;

    static DesktopNotificationRouter &instance();

    void watch(quint32 id, ActionHandler handler);
    void unwatch(quint32 id);

private:
    DesktopNotificationRouter() = default;
    void ensureConnected();

    QHash<quint32, ActionHandler> handlers_;
    bool actionsConnected_ = false;
    bool closedConnected_ = false;

private slots:
    void onActionInvoked(uint id, const QString &action);
    void onNotificationClosed(uint id, uint reason);
};

} // namespace linkdrop
