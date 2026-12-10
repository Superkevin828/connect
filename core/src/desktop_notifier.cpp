#include "desktop_notifier.h"

#include <QDBusConnection>

namespace linkdrop {
namespace {

constexpr auto kService = "org.freedesktop.Notifications";
constexpr auto kPath = "/org/freedesktop/Notifications";
constexpr auto kInterface = "org.freedesktop.Notifications";

} // namespace

DesktopNotificationRouter &DesktopNotificationRouter::instance()
{
    static DesktopNotificationRouter router;
    return router;
}

void DesktopNotificationRouter::ensureConnected()
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!actionsConnected_) {
        actionsConnected_ =
            bus.connect(QString::fromLatin1(kService), QString::fromLatin1(kPath),
                        QString::fromLatin1(kInterface), QStringLiteral("ActionInvoked"),
                        this, SLOT(onActionInvoked(uint, QString)));
    }
    if (!closedConnected_) {
        closedConnected_ =
            bus.connect(QString::fromLatin1(kService), QString::fromLatin1(kPath),
                        QString::fromLatin1(kInterface), QStringLiteral("NotificationClosed"),
                        this, SLOT(onNotificationClosed(uint, uint)));
    }
}

void DesktopNotificationRouter::watch(quint32 id, ActionHandler handler)
{
    ensureConnected();
    handlers_.insert(id, std::move(handler));
}

void DesktopNotificationRouter::unwatch(quint32 id)
{
    handlers_.remove(id);
}

void DesktopNotificationRouter::onActionInvoked(uint id, const QString &action)
{
    const auto handler = handlers_.take(id);
    if (handler)
        handler(action);
}

void DesktopNotificationRouter::onNotificationClosed(uint id, uint reason)
{
    Q_UNUSED(reason);
    handlers_.remove(id);
}

} // namespace linkdrop
