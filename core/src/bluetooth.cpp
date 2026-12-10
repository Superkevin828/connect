#include "linkdrop/bluetooth.h"

#include <QFile>

#include <cerrno>
#include <cstring>

#include <sys/socket.h>
#include <unistd.h>

#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif
#ifndef BTPROTO_RFCOMM
#define BTPROTO_RFCOMM 3
#endif

namespace linkdrop {

bool bluetoothAvailable()
{
    const int fd = ::socket(AF_BLUETOOTH, SOCK_STREAM, BTPROTO_RFCOMM);
    if (fd < 0)
        return false;
    ::close(fd);
    return QFile::exists(QStringLiteral("/sys/class/bluetooth"));
}

QString bluetoothStatus()
{
    const int fd = ::socket(AF_BLUETOOTH, SOCK_STREAM, BTPROTO_RFCOMM);
    if (fd >= 0) {
        ::close(fd);
        if (QFile::exists(QStringLiteral("/sys/class/bluetooth")))
            return QStringLiteral("Bluetooth RFCOMM is available");
        return QStringLiteral("Bluetooth controller is not present");
    }
    return QStringLiteral("Bluetooth RFCOMM is unavailable: %1")
        .arg(QString::fromLocal8Bit(std::strerror(errno)));
}

} // namespace linkdrop
