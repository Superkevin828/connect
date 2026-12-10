#pragma once

#include <QObject>
#include <QSslConfiguration>
#include <QString>

class QSslSocket;

namespace linkdrop {

class Channel : public QObject {
    Q_OBJECT
public:
    explicit Channel(QObject *parent = nullptr)
        : QObject(parent)
    {
    }

    virtual void write(const QByteArray &data) = 0;
    virtual void close() = 0;
    virtual QString peerAddress() const = 0;
    virtual quint16 peerPort() const = 0;
    virtual QString peerCertificateFingerprint() const = 0;
    virtual bool isOpen() const = 0;

signals:
    void ready();
    void dataReceived(const QByteArray &data);
    void closed();
    void errorOccurred(const QString &message);
};

class SocketChannel : public Channel {
    Q_OBJECT
public:
    static SocketChannel *connectToHost(const QString &host, quint16 port,
                                        const QSslConfiguration &configuration,
                                        QObject *parent = nullptr);
    static SocketChannel *adopt(QSslSocket *socket, QObject *parent = nullptr);

    ~SocketChannel() override;

    void write(const QByteArray &data) override;
    void close() override;
    QString peerAddress() const override;
    quint16 peerPort() const override;
    QString peerCertificateFingerprint() const override;
    bool isOpen() const override;

private:
    explicit SocketChannel(QSslSocket *socket, QObject *parent);
    void attach();

    QSslSocket *socket_ = nullptr;
    bool readyEmitted_ = false;
};

} // namespace linkdrop
