#include "linkdrop/channel.h"

#include "linkdrop/crypto.h"

#include <QHostAddress>
#include <QTimer>
#include <QSslSocket>

namespace linkdrop {

SocketChannel::SocketChannel(QSslSocket *socket, QObject *parent)
    : Channel(parent)
    , socket_(socket)
{
    socket_->setParent(this);
    attach();
}

SocketChannel::~SocketChannel()
{
    if (socket_)
        socket_->deleteLater();
}

SocketChannel *SocketChannel::connectToHost(const QString &host, quint16 port,
                                            const QSslConfiguration &configuration,
                                            QObject *parent)
{
    auto *socket = new QSslSocket;
    auto *channel = new SocketChannel(socket, parent);
    socket->setSslConfiguration(configuration);
    socket->setPeerVerifyMode(QSslSocket::VerifyNone);
    socket->connectToHostEncrypted(host, port);
    return channel;
}

SocketChannel *SocketChannel::adopt(QSslSocket *socket, QObject *parent)
{
    auto *channel = new SocketChannel(socket, parent);
    if (socket->isEncrypted()) {
        QTimer::singleShot(0, channel, [channel] {
            if (channel->readyEmitted_)
                return;
            channel->readyEmitted_ = true;
            emit channel->ready();
            if (channel->socket_->bytesAvailable() > 0)
                emit channel->dataReceived(channel->socket_->readAll());
        });
    }
    return channel;
}

void SocketChannel::attach()
{
    socket_->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    connect(socket_, &QSslSocket::encrypted, this, [this] {
        if (readyEmitted_)
            return;
        readyEmitted_ = true;
        emit ready();
        if (socket_->bytesAvailable() > 0)
            emit dataReceived(socket_->readAll());
    });
    connect(socket_, &QSslSocket::readyRead, this, [this] {
        if (!readyEmitted_)
            return;
        const QByteArray data = socket_->readAll();
        if (!data.isEmpty())
            emit dataReceived(data);
    });
    connect(socket_, &QSslSocket::disconnected, this, [this] {
        emit closed();
    });
    connect(socket_, &QSslSocket::errorOccurred, this,
            [this](QAbstractSocket::SocketError) {
                emit errorOccurred(socket_->errorString());
            });
}

void SocketChannel::write(const QByteArray &data)
{
    if (!socket_ || socket_->state() != QAbstractSocket::ConnectedState)
        return;
    socket_->write(data);
    socket_->flush();
}

void SocketChannel::close()
{
    if (!socket_)
        return;
    socket_->disconnectFromHost();
    if (socket_->state() != QAbstractSocket::UnconnectedState)
        socket_->abort();
}

QString SocketChannel::peerAddress() const
{
    if (!socket_)
        return {};
    return socket_->peerAddress().toString();
}

quint16 SocketChannel::peerPort() const
{
    return socket_ ? socket_->peerPort() : 0;
}

QString SocketChannel::peerCertificateFingerprint() const
{
    return ::linkdrop::peerCertificateFingerprint(socket_);
}

bool SocketChannel::isOpen() const
{
    return socket_ && socket_->state() == QAbstractSocket::ConnectedState;
}

} // namespace linkdrop
