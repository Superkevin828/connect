#pragma once

#include <QByteArray>
#include <QList>
#include <QObject>
#include <QPair>
#include <QString>
#include <QUdpSocket>

namespace linkdrop {

class UdpDiscovery : public QObject {
    Q_OBJECT
public:
    explicit UdpDiscovery(QObject *parent = nullptr);
    bool start(quint16 port, QString *error = nullptr);
    void stop();
    void send(const QByteArray &data,
              const QList<QPair<QString, quint16>> &targets);
    quint16 localPort() const;

signals:
    void beaconReceived(const QByteArray &data, const QString &sourceAddress,
                        quint16 sourcePort);

private slots:
    void readPendingDatagrams();

private:
    QUdpSocket socket_;
};

} // namespace linkdrop
