#include "linkdrop/udp_discovery.h"

#include "linkdrop/constants.h"

#include <QHostAddress>
#include <QNetworkDatagram>
#include <QVariant>

#include <netinet/in.h>
#include <sys/socket.h>

namespace linkdrop {

UdpDiscovery::UdpDiscovery(QObject *parent)
    : QObject(parent)
{
    connect(&socket_, &QUdpSocket::readyRead, this, &UdpDiscovery::readPendingDatagrams);
}

bool UdpDiscovery::start(quint16 port, QString *error)
{
    if (socket_.state() != QAbstractSocket::UnconnectedState)
        stop();
    if (!socket_.bind(QHostAddress::AnyIPv4, port,
                      QUdpSocket::ReuseAddressHint | QUdpSocket::ShareAddress)) {
        if (error)
            *error = socket_.errorString();
        return false;
    }

    const qintptr fd = socket_.socketDescriptor();
    if (fd >= 0) {
        int enabled = 1;
        setsockopt(static_cast<int>(fd), SOL_SOCKET, SO_BROADCAST, &enabled, sizeof(enabled));
        setsockopt(static_cast<int>(fd), SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled));
        ip_mreq membership{};
        membership.imr_multiaddr.s_addr =
            htonl(QHostAddress(kMulticastGroup).toIPv4Address());
        membership.imr_interface.s_addr = htonl(INADDR_ANY);
        setsockopt(static_cast<int>(fd), IPPROTO_IP, IP_ADD_MEMBERSHIP, &membership,
                   sizeof(membership));
    }
    socket_.setSocketOption(QAbstractSocket::MulticastLoopbackOption, QVariant(1));
    return true;
}

void UdpDiscovery::stop()
{
    socket_.close();
}

void UdpDiscovery::send(const QByteArray &data,
                        const QList<QPair<QString, quint16>> &targets)
{
    for (const auto &target : targets) {
        const QHostAddress address(target.first);
        if (address.isNull())
            continue;
        socket_.writeDatagram(data, address, target.second);
    }
}

quint16 UdpDiscovery::localPort() const
{
    return socket_.localPort();
}

void UdpDiscovery::readPendingDatagrams()
{
    while (socket_.hasPendingDatagrams()) {
        const QNetworkDatagram datagram = socket_.receiveDatagram();
        if (!datagram.isValid())
            continue;
        emit beaconReceived(datagram.data(), datagram.senderAddress().toString(),
                            static_cast<quint16>(datagram.senderPort()));
    }
}

} // namespace linkdrop
