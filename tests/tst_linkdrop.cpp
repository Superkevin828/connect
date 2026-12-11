#include "linkdrop/constants.h"
#include "linkdrop/crypto.h"
#include "linkdrop/engine.h"
#include "linkdrop/framing.h"
#include "linkdrop/identity.h"
#include "linkdrop/netinfo.h"
#include "linkdrop/peers.h"
#include "linkdrop/settings.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace linkdrop;

namespace {

bool hasEvent(const QSignalSpy &spy, const QString &name)
{
    for (int i = 0; i < spy.size(); ++i) {
        if (spy.at(i).at(0).toString() == name)
            return true;
    }
    return false;
}

QJsonObject eventData(const QSignalSpy &spy, const QString &name)
{
    for (int i = spy.size() - 1; i >= 0; --i) {
        if (spy.at(i).at(0).toString() == name)
            return qvariant_cast<QJsonObject>(spy.at(i).at(1));
    }
    return {};
}

bool waitForEvent(const QSignalSpy &spy, const QString &name, int timeoutMs = 15000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (hasEvent(spy, name))
            return true;
        QTest::qWait(20);
    }
    return hasEvent(spy, name);
}

QString hashFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(&file);
    return QString::fromLatin1(hash.result().toHex());
}

} // namespace

class TestLinkDrop : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void framingRoundTrip();
    void cryptoAndIdentity();
    void pairCodeVector();
    void peerStoreRoundTrip();
    void settingsRoundTrip();
    void netInfoHelpers();
    void engineIntegration();
};

void TestLinkDrop::initTestCase()
{
    qRegisterMetaType<QJsonObject>("QJsonObject");
}

void TestLinkDrop::framingRoundTrip()
{
    const QByteArray payload = QByteArray("payload") + QByteArray(200, 'x');
    const QByteArray encoded =
        encodeFrame({{"type", "test"}, {"flag", true}}, payload);
    QVERIFY(!encoded.isEmpty());

    FrameReader reader;
    Frame frame;
    QString error;
    for (int i = 0; i < encoded.size(); ++i) {
        reader.feed(encoded.mid(i, 1));
        const auto result = reader.next(&frame, &error);
        if (i + 1 < encoded.size()) {
            QCOMPARE(result, FrameReader::Result::NeedMore);
        } else {
            QCOMPARE(result, FrameReader::Result::Ready);
        }
    }
    QCOMPARE(frame.header.value("type").toString(), QStringLiteral("test"));
    QCOMPARE(frame.header.value("flag").toBool(), true);
    QCOMPARE(frame.payload, payload);
    QCOMPARE(reader.next(&frame, &error), FrameReader::Result::NeedMore);

    QVERIFY(encodeFrame({{"type", "too-large"}}, QByteArray(kMaxPayload + 1, 'x')).isEmpty());
}

void TestLinkDrop::cryptoAndIdentity()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const Identity identity = Identity::create(temp.path(), QStringLiteral("unit-test"));
    QVERIFY(!identity.uuid.isEmpty());
    QCOMPARE(identity.ed25519PublicRaw.size(), 32);
    QCOMPARE(identity.ed25519PublicB64.toLatin1().size(),
             identity.ed25519PublicRaw.toBase64().size());
    QVERIFY(!identity.tlsFingerprint.isEmpty());
    QVERIFY(!identity.tlsCertificate.isNull());
    QVERIFY(!identity.tlsKey.isNull());

    const QByteArray clientNonce(32, 'a');
    const QByteArray serverNonce(32, 'b');
    const QByteArray transcript =
        sessionTranscript(identity.uuid, QStringLiteral("peer"), clientNonce,
                          serverNonce, identity.tlsFingerprint,
                          QStringLiteral("peer-fingerprint"));
    const QString signature = signAuth(identity, transcript);
    QVERIFY(verifyAuth(identity.ed25519PublicB64, transcript, signature));
    QVERIFY(!verifyAuth(identity.ed25519PublicB64, transcript + "x", signature));

    const QString code = derivePairCode(identity.uuid, identity.ed25519PublicB64,
                                        identity.tlsFingerprint, "peer-uuid",
                                        "peer-pub", "peer-fp");
    QCOMPARE(code.size(), 6);
    QCOMPARE(code,
             derivePairCode(identity.uuid, identity.ed25519PublicB64,
                            identity.tlsFingerprint, "peer-uuid", "peer-pub",
                            "peer-fp"));
    const QString pairSignature = signPairConfirm(identity, transcript, code);
    QVERIFY(verifyPairConfirm(identity.ed25519PublicB64, transcript, code,
                              pairSignature));
    const QString wrongCode = code == QStringLiteral("000000") ? QStringLiteral("000001")
                                                                : QStringLiteral("000000");
    QVERIFY(!verifyPairConfirm(identity.ed25519PublicB64, transcript, wrongCode,
                               pairSignature));

    const Identity loaded = Identity::load(temp.path());
    QCOMPARE(loaded.uuid, identity.uuid);
    QCOMPARE(loaded.ed25519PublicB64, identity.ed25519PublicB64);
    QCOMPARE(loaded.tlsFingerprint, identity.tlsFingerprint);

    const Identity reset = Identity::reset(temp.path(), QStringLiteral("reset"));
    QVERIFY(reset.uuid != identity.uuid);
    QCOMPARE(Identity::load(temp.path()).uuid, reset.uuid);
}

void TestLinkDrop::pairCodeVector()
{
    const QString uuidA = QStringLiteral("11111111-2222-3333-4444-555555555555");
    const QString pubA = QStringLiteral("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=");
    const QString fpA =
        QStringLiteral("00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff");
    const QString uuidB = QStringLiteral("99999999-8888-7777-6666-555555555501");
    const QString pubB = QStringLiteral("BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB=");
    const QString fpB =
        QStringLiteral("ffeeddccbbaa99887766554433221100ffeeddccbbaa99887766554433221100");

    QCOMPARE(derivePairCode(uuidA, pubA, fpA, uuidB, pubB, fpB),
             QStringLiteral("950277"));
    QCOMPARE(derivePairCode(uuidB, pubB, fpB, uuidA, pubA, fpA),
             QStringLiteral("950277"));
}

void TestLinkDrop::peerStoreRoundTrip()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = QDir(temp.path()).filePath("peers.json");
    PeerStore store(path);
    Peer peer;
    peer.uuid = QStringLiteral("peer-1");
    peer.name = QStringLiteral("Peer One");
    peer.ed25519Public = QStringLiteral("public");
    peer.tlsFingerprint = QStringLiteral("fingerprint");
    peer.addEndpoint(QStringLiteral("192.168.1.4:47391"));
    store.add(peer);
    QVERIFY(store.setPermission(peer.uuid, QStringLiteral("files"), false));
    store.touch(peer.uuid, QStringLiteral("192.168.1.5:47391"));

    PeerStore loaded(path);
    const Peer *reloaded = loaded.get(peer.uuid);
    QVERIFY(reloaded);
    QCOMPARE(reloaded->name, peer.name);
    QCOMPARE(reloaded->ed25519Public, peer.ed25519Public);
    QCOMPARE(reloaded->endpoints.first(), QStringLiteral("192.168.1.5:47391"));
    QVERIFY(reloaded->endpoints.contains(QStringLiteral("192.168.1.4:47391")));
    QVERIFY(!reloaded->allows(QStringLiteral("files")));
    QVERIFY(reloaded->allows(QStringLiteral("clipboard")));
}

void TestLinkDrop::settingsRoundTrip()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = QDir(temp.path()).filePath("settings.json");
    Settings settings(QJsonObject{}, path);
    settings.set("port", 49123);
    settings.set("device_name", QStringLiteral("Unit Test"));
    settings.set("downloads_dir", QDir(temp.path()).filePath("downloads"));
    settings.save();

    const Settings loaded = Settings::load(path);
    QCOMPARE(loaded.integer("port"), 49123);
    QCOMPARE(loaded.string("device_name"), QStringLiteral("Unit Test"));
    QCOMPARE(loaded.downloadsPath(), QDir::cleanPath(QDir(temp.path()).filePath("downloads")));
    QVERIFY(QDir(loaded.downloadsPath()).exists());
    QCOMPARE(loaded.integer("discovery_port"), static_cast<int>(kDiscoveryPort));
    QCOMPARE(loaded.boolean("clipboard_auto_send"), false);
}

void TestLinkDrop::netInfoHelpers()
{
    QCOMPARE(classifyLink(QStringLiteral("127.0.0.1"), QStringLiteral("192.168.1.1")),
             QStringLiteral("wifi"));
    QCOMPARE(classifyLink(QStringLiteral("192.168.43.1"),
                          QStringLiteral("192.168.43.1")),
             QStringLiteral("hotspot"));
    QVERIFY(isHotspotIp(QStringLiteral("10.42.0.5")));
    QVERIFY(!isHotspotIp(QStringLiteral("192.168.1.5")));

    const auto v4 = parseEndpoint(QStringLiteral("192.168.1.4:47391"));
    QVERIFY(v4.has_value());
    QCOMPARE(v4->host, QStringLiteral("192.168.1.4"));
    QCOMPARE(v4->port, static_cast<quint16>(47391));
    const auto v6 = parseEndpoint(QStringLiteral("[fe80::1]:47391"));
    QVERIFY(v6.has_value());
    QCOMPARE(v6->host, QStringLiteral("fe80::1"));
    QCOMPARE(v6->port, static_cast<quint16>(47391));
    QCOMPARE(formatEndpoint(QStringLiteral("fe80::1"), 47391),
             QStringLiteral("[fe80::1]:47391"));
    QVERIFY(!parseEndpoint(QStringLiteral("bad-endpoint")).has_value());
}

void TestLinkDrop::engineIntegration()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString base = temp.path();

    Engine::Options serverOptions;
    serverOptions.configDir = QDir(base).filePath("server-config");
    serverOptions.autoConfirmPairing = true;
    serverOptions.enablePcActions = false;
    serverOptions.enableUdp = false;
    serverOptions.enableMdns = false;
    serverOptions.enableBt = false;
    serverOptions.overrides = QJsonObject{
        {"port", 0},
        {"discovery_port", 0},
        {"clipboard_auto_send", false},
        {"downloads_dir", QDir(base).filePath("server-downloads")},
    };
    Engine server(serverOptions);
    QString error;
    QVERIFY2(server.start(&error), qPrintable(error));
    QVERIFY(server.port() != 0);

    Engine::Options clientOptions;
    clientOptions.configDir = QDir(base).filePath("client-config");
    clientOptions.autoConfirmPairing = true;
    clientOptions.enablePcActions = false;
    clientOptions.enableUdp = false;
    clientOptions.enableMdns = false;
    clientOptions.enableBt = false;
    clientOptions.overrides = QJsonObject{
        {"port", 0},
        {"discovery_port", 0},
        {"clipboard_auto_send", false},
        {"known_gateway_probe", false},
        {"hotspot_ips", QJsonArray()},
        {"extra_probe_hosts", QJsonArray()},
        {"downloads_dir", QDir(base).filePath("client-downloads")},
        {"extra_probe_endpoints",
         QJsonArray{QStringLiteral("127.0.0.1:%1").arg(server.port())}},
    };
    Engine client(clientOptions);
    QVERIFY2(client.start(&error), qPrintable(error));

    QSignalSpy serverEvents(&server, &Engine::eventOccurred);
    QSignalSpy clientEvents(&client, &Engine::eventOccurred);

    const QString serverUuid = server.identity().uuid;
    const QString clientUuid = client.identity().uuid;
    QVERIFY(!serverUuid.isEmpty());
    QVERIFY(!clientUuid.isEmpty());

    QVERIFY(client.connectToPeer(serverUuid));
    QVERIFY(waitForEvent(clientEvents, QStringLiteral("connected")));
    QVERIFY(waitForEvent(serverEvents, QStringLiteral("connected")));

    QVERIFY(client.initiatePair(serverUuid));
    QVERIFY(waitForEvent(clientEvents, QStringLiteral("paired"), 15000));
    QVERIFY(waitForEvent(serverEvents, QStringLiteral("paired"), 15000));
    QVERIFY(client.peers().get(serverUuid));
    QVERIFY(server.peers().get(clientUuid));

    serverEvents.clear();
    QVERIFY(client.sendClipboard(QStringLiteral("clipboard integration payload")));
    QVERIFY(waitForEvent(serverEvents, QStringLiteral("clipboard")));
    QCOMPARE(eventData(serverEvents, QStringLiteral("clipboard"))
                 .value("text")
                 .toString(),
             QStringLiteral("clipboard integration payload"));

    serverEvents.clear();
    clientEvents.clear();
    QVERIFY(client.sendSms(QStringLiteral("+10000000000"),
                           QStringLiteral("integration sms")));
    QVERIFY(waitForEvent(serverEvents, QStringLiteral("sms")));
    const QString messageId =
        eventData(serverEvents, QStringLiteral("sms")).value("msg_id").toString();
    QVERIFY(!messageId.isEmpty());
    QVERIFY(server.messageIds().contains(messageId));
    QVERIFY(server.replyTo(messageId, QStringLiteral("integration reply")));
    QVERIFY(waitForEvent(clientEvents, QStringLiteral("reply_received")));
    QVERIFY(!server.messageIds().contains(messageId));

    serverEvents.clear();
    QVERIFY(client.sendNotification(QStringLiteral("Integration"),
                                    QStringLiteral("notification body")));
    QVERIFY(waitForEvent(serverEvents, QStringLiteral("notification")));
    const QString notificationId =
        eventData(serverEvents, QStringLiteral("notification"))
            .value("msg_id")
            .toString();
    QVERIFY(!notificationId.isEmpty());
    QVERIFY(server.dismissMessage(notificationId));
    QVERIFY(!server.messageIds().contains(notificationId));

    clientEvents.clear();
    QVERIFY(client.sendCommand(serverUuid, QStringLiteral("ring"),
                               QStringLiteral("start")));
    QVERIFY(waitForEvent(clientEvents, QStringLiteral("command_result")));
    QCOMPARE(eventData(clientEvents, QStringLiteral("command_result"))
                 .value("ok")
                 .toBool(),
             false);

    const QString payloadPath = QDir(base).filePath("payload.bin");
    QFile payloadFile(payloadPath);
    QVERIFY(payloadFile.open(QIODevice::WriteOnly));
    QByteArray payload(1024 * 1024 + 123, Qt::Uninitialized);
    for (int i = 0; i < payload.size(); ++i)
        payload[i] = static_cast<char>((i * 31 + 7) & 0xff);
    QCOMPARE(payloadFile.write(payload), static_cast<qint64>(payload.size()));
    payloadFile.close();
    const QString payloadHash = hashFile(payloadPath);
    QVERIFY(!payloadHash.isEmpty());

    serverEvents.clear();
    QVERIFY(client.sendFile(serverUuid, payloadPath));
    QVERIFY(waitForEvent(serverEvents, QStringLiteral("file_complete"), 30000));
    const QJsonObject complete =
        eventData(serverEvents, QStringLiteral("file_complete"));
    const QString receivedPath = complete.value("path").toString();
    QVERIFY(QFile::exists(receivedPath));
    QCOMPARE(QFileInfo(receivedPath).size(), payload.size());
    QCOMPARE(hashFile(receivedPath), payloadHash);

    const QString emptyPath = QDir(base).filePath("empty.bin");
    QFile emptyFile(emptyPath);
    QVERIFY(emptyFile.open(QIODevice::WriteOnly));
    emptyFile.close();

    serverEvents.clear();
    QVERIFY(client.sendFile(serverUuid, emptyPath));
    QVERIFY(waitForEvent(serverEvents, QStringLiteral("file_complete"), 30000));
    const QString emptyReceived =
        eventData(serverEvents, QStringLiteral("file_complete")).value("path").toString();
    QVERIFY(QFile::exists(emptyReceived));
    QCOMPARE(QFileInfo(emptyReceived).size(), static_cast<qint64>(0));

    client.stop();
    server.stop();
}

QTEST_GUILESS_MAIN(TestLinkDrop)

#include "tst_linkdrop.moc"
