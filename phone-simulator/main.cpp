#include "linkdrop/constants.h"
#include "linkdrop/engine.h"
#include "linkdrop/peer_session.h"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QUuid>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSocketNotifier>
#include <QTimer>
#include <QTextStream>

#include <iostream>
#include <string>

#include <unistd.h>

using namespace linkdrop;

namespace {

QTextStream &output()
{
    static QTextStream stream(stdout);
    return stream;
}

void printLine(const QString &text)
{
    output() << text << Qt::endl;
}

void printJson(const QString &label, const QJsonObject &data)
{
    printLine(QStringLiteral("%1 %2").arg(
        label, QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact))));
}

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication application(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("linkdrop-phone-simulator"));

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("LinkDrop phone simulator (C++/Qt transport and feature harness)"));
    parser.addHelpOption();
    parser.addOption(
        {{"c", "config"}, QStringLiteral("Config directory"), QStringLiteral("path")});
    parser.addOption({{"n", "name"}, QStringLiteral("Device name"), QStringLiteral("name")});
    parser.addOption(
        {{"p", "port"}, QStringLiteral("TCP listen port (0 for ephemeral)"),
         QStringLiteral("port")});
    parser.addOption({{"d", "discovery-port"}, QStringLiteral("UDP/mDNS discovery port"),
                      QStringLiteral("port")});
    parser.addOption({{"a", "auto-confirm"}, QStringLiteral("Automatically confirm pairing")});
    parser.addOption(QCommandLineOption(QStringLiteral("no-udp"),
                                        QStringLiteral("Disable UDP discovery")));
    parser.addOption(QCommandLineOption(QStringLiteral("no-mdns"),
                                        QStringLiteral("Disable mDNS discovery")));
    parser.addOption(QCommandLineOption(QStringLiteral("no-bt"),
                                        QStringLiteral("Disable Bluetooth status")));
    parser.process(application);

    Engine::Options options;
    options.configDir = parser.value(QStringLiteral("config"));
    if (options.configDir.isEmpty())
        options.configDir = qEnvironmentVariable("LINKDROP_PHONE_CONFIG_DIR");
    if (options.configDir.isEmpty())
        options.configDir = QDir::home().filePath(QStringLiteral(".config/linkdrop-phone"));
    options.identityName = parser.value(QStringLiteral("name"));
    if (options.identityName.isEmpty())
        options.identityName = QStringLiteral("phone-simulator");
    options.autoConfirmPairing = parser.isSet(QStringLiteral("auto-confirm"));
    if (parser.isSet(QStringLiteral("no-udp")))
        options.enableUdp = false;
    if (parser.isSet(QStringLiteral("no-mdns")))
        options.enableMdns = false;
    if (parser.isSet(QStringLiteral("no-bt")))
        options.enableBt = false;
    if (parser.isSet(QStringLiteral("port")))
        options.overrides.insert("port", parser.value(QStringLiteral("port")).toInt());
    if (parser.isSet(QStringLiteral("discovery-port")))
        options.overrides.insert("discovery_port",
                                 parser.value(QStringLiteral("discovery-port")).toInt());

    Engine engine(options);
    QObject::connect(&engine, &Engine::eventOccurred,
                     [](const QString &name, const QJsonObject &data) {
                         printJson(QStringLiteral("[event] ") + name, data);
                     });

    QString mirrorPeer;
    QString mirrorSessionId;
    bool mirrorOffered = false;
    bool mirrorActive = false;
    bool mirrorNeedKeyframe = true;
    qint64 mirrorFrames = 0;
    qint64 mirrorLastVideo = -1;
    QElapsedTimer mirrorClock;
    QTimer mirrorTimer;
    mirrorTimer.setInterval(20);
    auto resetMirror = [&] {
        mirrorTimer.stop();
        mirrorPeer.clear();
        mirrorSessionId.clear();
        mirrorOffered = false;
        mirrorActive = false;
        mirrorNeedKeyframe = true;
        mirrorFrames = 0;
        mirrorLastVideo = -1;
    };
    QObject::connect(&mirrorTimer, &QTimer::timeout, [&] {
        if (!mirrorActive)
            return;
        PeerSession *session = engine.anySession(mirrorPeer);
        if (!session || !session->trusted()) {
            resetMirror();
            return;
        }
        const qint64 pts = mirrorClock.elapsed();
        if (pts - mirrorLastVideo >= 33) {
            const bool keyframe = mirrorNeedKeyframe || mirrorFrames % 60 == 0;
            if (session->send(
                    {{"type", "mirror_video"},
                     {"v", kProtocolVersion},
                     {"session_id", mirrorSessionId},
                     {"pts_ms", pts},
                     {"codec", "h264"},
                     {"keyframe", keyframe}},
                    QByteArray(20000, static_cast<char>(0x5a)))) {
                mirrorNeedKeyframe = false;
                mirrorLastVideo = pts;
                ++mirrorFrames;
            }
        }
        session->send({{"type", "mirror_audio"},
                       {"v", kProtocolVersion},
                       {"session_id", mirrorSessionId},
                       {"pts_ms", pts},
                       {"codec", "aac"},
                       {"sample_rate", 48000},
                       {"channels", 2}},
                      QByteArray(640, static_cast<char>(0x33)));
    });
    QObject::connect(&engine, &Engine::mirrorControlReceived, [&](const QString &uuid,
                                                                 const QString &type,
                                                                 const QJsonObject &header,
                                                                 const QByteArray &) {
        if (uuid != mirrorPeer)
            return;
        if (type == QStringLiteral("mirror_accept") && mirrorOffered) {
            if (header.value("session_id").toString() != mirrorSessionId)
                return;
            mirrorOffered = false;
            mirrorActive = true;
            mirrorNeedKeyframe = true;
            mirrorFrames = 0;
            mirrorLastVideo = -1;
            mirrorClock.restart();
            mirrorTimer.start();
            printLine(QStringLiteral("[mirror] accepted"));
        } else if (type == QStringLiteral("mirror_reject") && mirrorOffered) {
            printLine(QStringLiteral("[mirror] rejected: ")
                      + header.value("reason").toString());
            resetMirror();
        } else if (type == QStringLiteral("mirror_stop")
                   && (mirrorActive || mirrorOffered)) {
            printLine(QStringLiteral("[mirror] stopped: ")
                      + header.value("reason").toString());
            resetMirror();
        } else if (type == QStringLiteral("mirror_keyframe") && mirrorActive) {
            mirrorNeedKeyframe = true;
        }
    });

    QString error;
    if (!engine.start(&error)) {
        output() << "Cannot start: " << error << Qt::endl;
        return 1;
    }

    printLine(QStringLiteral("LinkDrop phone simulator"));
    printLine(QStringLiteral("  identity: %1 (%2)")
                  .arg(engine.identity().name, engine.identity().uuid));
    printLine(QStringLiteral("  config:   %1").arg(options.configDir));
    printLine(QStringLiteral("  port:     %1").arg(engine.port()));
    printLine(QStringLiteral("Commands: list, connect <uuid>, pair <uuid>, "
                             "confirm <uuid> [yes|no], clip <text>, clip-now, "
                             "notify <title> <text>, sms <sender> <text>, "
                             "file <uuid> <path>, reply <msg-id> <text>, "
                             "dismiss <msg-id>, messages, ring <uuid>, "
                             "stop-ring <uuid>, lock <uuid>, mirror-start <uuid>, "
                             "mirror-stop, quit"));

    QSocketNotifier notifier(STDIN_FILENO, QSocketNotifier::Read);
    QObject::connect(&notifier, &QSocketNotifier::activated, [&] {
        std::string line;
        if (!std::getline(std::cin, line)) {
            application.quit();
            return;
        }
        QString text = QString::fromStdString(line).trimmed();
        if (text.isEmpty())
            return;
        QTextStream stream(&text);
        QString command;
        stream >> command;

        if (command == QStringLiteral("quit") || command == QStringLiteral("exit")) {
            application.quit();
        } else if (command == QStringLiteral("help")) {
            printLine(QStringLiteral("list | connect <uuid> | pair <uuid> | "
                                     "confirm <uuid> [yes|no] | clip <text> | clip-now | "
                                     "notify <title> <text> | sms <sender> <text> | "
                                     "file <uuid> <path> | reply <msg-id> <text> | "
                                     "dismiss <msg-id> | messages | ring <uuid> | "
                                     "stop-ring <uuid> | lock <uuid> | "
                                     "mirror-start <uuid> | mirror-stop | quit"));
        } else if (command == QStringLiteral("list")) {
            printJson(QStringLiteral("paired"), QJsonObject{{"peers", engine.peerStatus()}});
            printJson(QStringLiteral("nearby"),
                      QJsonObject{{"devices", engine.unpairedDevices()}});
        } else if (command == QStringLiteral("connect")) {
            QString uuid;
            stream >> uuid;
            if (!engine.connectToPeer(uuid))
                printLine(QStringLiteral("cannot connect: ") + uuid);
        } else if (command == QStringLiteral("pair")) {
            QString uuid;
            stream >> uuid;
            if (!engine.initiatePair(uuid))
                printLine(QStringLiteral("cannot pair: ") + uuid);
        } else if (command == QStringLiteral("confirm")) {
            QString uuid;
            stream >> uuid;
            QString answer;
            stream >> answer;
            engine.confirmPair(uuid, answer != QStringLiteral("no"));
        } else if (command == QStringLiteral("clip")) {
            const QString value = stream.readLine().trimmed();
            if (!engine.sendClipboard(value))
                printLine(QStringLiteral("clipboard not sent"));
        } else if (command == QStringLiteral("clip-now")) {
            if (!engine.sendCurrentClipboard())
                printLine(QStringLiteral("clipboard not sent"));
        } else if (command == QStringLiteral("notify")) {
            QString title;
            stream >> title;
            const QString body = stream.readLine().trimmed();
            if (!engine.sendNotification(title, body))
                printLine(QStringLiteral("notification not sent"));
        } else if (command == QStringLiteral("sms")) {
            QString sender;
            stream >> sender;
            const QString body = stream.readLine().trimmed();
            if (!engine.sendSms(sender, body))
                printLine(QStringLiteral("sms not sent"));
        } else if (command == QStringLiteral("file")) {
            QString uuid;
            stream >> uuid;
            const QString path = stream.readLine().trimmed();
            if (!engine.sendFile(uuid, path))
                printLine(QStringLiteral("file not sent"));
        } else if (command == QStringLiteral("reply")) {
            QString messageId;
            stream >> messageId;
            const QString body = stream.readLine().trimmed();
            if (!engine.replyTo(messageId, body))
                printLine(QStringLiteral("reply failed"));
        } else if (command == QStringLiteral("dismiss")) {
            QString messageId;
            stream >> messageId;
            printLine(engine.dismissMessage(messageId) ? QStringLiteral("dismissed")
                                                       : QStringLiteral("unknown message"));
        } else if (command == QStringLiteral("messages")) {
            QJsonArray rows;
            for (const QString &messageId : engine.messageIds())
                rows.append(engine.message(messageId));
            printJson(QStringLiteral("messages"), QJsonObject{{"rows", rows}});
        } else if (command == QStringLiteral("ring")) {
            QString uuid;
            stream >> uuid;
            if (!engine.ringPhone(uuid))
                printLine(QStringLiteral("ring failed"));
        } else if (command == QStringLiteral("stop-ring")) {
            QString uuid;
            stream >> uuid;
            if (!engine.stopRingingPhone(uuid))
                printLine(QStringLiteral("stop failed"));
        } else if (command == QStringLiteral("lock")) {
            QString uuid;
            stream >> uuid;
            if (!engine.lockPhone(uuid))
                printLine(QStringLiteral("lock failed"));
        } else if (command == QStringLiteral("mirror-start")) {
            QString uuid;
            stream >> uuid;
            PeerSession *session = engine.anySession(uuid);
            if (!session || !session->trusted()) {
                printLine(QStringLiteral("no trusted session: ") + uuid);
            } else {
                resetMirror();
                mirrorPeer = uuid;
                mirrorSessionId = QUuid::createUuid().toString(QUuid::WithoutBraces);
                mirrorOffered = true;
                if (!session->send(
                        {{"type", "mirror_offer"},
                         {"v", kProtocolVersion},
                         {"session_id", mirrorSessionId},
                         {"video", QJsonObject{{"codec", "h264"},
                                               {"width", 1280},
                                               {"height", 720},
                                               {"fps", 30},
                                               {"bitrate", 3500000}}},
                         {"audio", QJsonObject{{"codec", "aac"},
                                               {"sample_rate", 48000},
                                               {"channels", 2}}}},
                        {})) {
                    resetMirror();
                    printLine(QStringLiteral("mirror offer failed"));
                } else {
                    printLine(QStringLiteral("[mirror] offered session ")
                              + mirrorSessionId);
                }
            }
        } else if (command == QStringLiteral("mirror-stop")) {
            if (!mirrorPeer.isEmpty()) {
                if (PeerSession *session = engine.anySession(mirrorPeer))
                    session->send({{"type", "mirror_stop"},
                                   {"v", kProtocolVersion},
                                   {"session_id", mirrorSessionId},
                                   {"reason", "user_stop"}},
                                  {});
                printLine(QStringLiteral("[mirror] stopped locally"));
                resetMirror();
            }
        } else {
            printLine(QStringLiteral("unknown command: ") + command);
        }
    });

    return application.exec();
}
