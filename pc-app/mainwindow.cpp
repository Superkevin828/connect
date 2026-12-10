#include "mainwindow.h"

#include "linkdrop/engine.h"
#include "linkdrop/settings.h"

#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QStyle>
#include <QSystemTrayIcon>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

using namespace linkdrop;

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    buildUi();
    setWindowTitle(QStringLiteral("LinkDrop"));
    buildTray();

    Engine::Options options;
    const QString configOverride = qEnvironmentVariable("LINKDROP_CONFIG_DIR");
    if (!configOverride.isEmpty())
        options.configDir = configOverride;
    options.identityName = QStringLiteral("Linux PC");
    engine_ = new Engine(options, this);
    connect(engine_, &Engine::eventOccurred, this, &MainWindow::onEvent);

    QString error;
    if (!engine_->start(&error)) {
        statusLabel_->setText(QStringLiteral("Failed to start: ") + error);
        QMessageBox::critical(this, QStringLiteral("LinkDrop"), error);
    } else {
        identityLabel_->setText(
            QStringLiteral("%1  •  %2  •  port %3")
                .arg(engine_->identity().name, engine_->identity().uuid.left(8))
                .arg(engine_->port()));
        statusLabel_->setText(QStringLiteral("Listening"));
    }
    clipboardCheck_->setChecked(engine_->settings().boolean("clipboard_sync", true));
    connect(clipboardCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        engine_->setClipboardSync(checked);
    });
    desktopNotifyCheck_->setChecked(engine_->settings().boolean("notify_desktop", true));
    connect(desktopNotifyCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        engine_->updateSetting(QStringLiteral("notify_desktop"), checked);
    });
    notificationSoundCheck_->setChecked(engine_->settings().boolean("notify_sound", true));
    connect(notificationSoundCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        engine_->updateSetting(QStringLiteral("notify_sound"), checked);
    });
    closeToTrayCheck_->setChecked(engine_->settings().boolean("close_to_tray", true));
    connect(closeToTrayCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        engine_->updateSetting(QStringLiteral("close_to_tray"), checked);
    });
    ringDurationSpin_->setValue(
        qBound(ringDurationSpin_->minimum(),
               engine_->settings().integer("ring_duration", 120),
               ringDurationSpin_->maximum()));
    connect(ringDurationSpin_, &QSpinBox::valueChanged, this, [this](int value) {
        engine_->updateSetting(QStringLiteral("ring_duration"), value);
    });
    connect(refreshTimer_, &QTimer::timeout, this, &MainWindow::refreshDevices);
    refreshTimer_->start(2000);
    refreshDevices();
    refreshMessages();
}

MainWindow::~MainWindow()
{
    if (engine_)
        engine_->stop();
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    const bool closeToTray =
        !forceQuit_ && engine_ && trayIcon_
        && QSystemTrayIcon::isSystemTrayAvailable() && trayIcon_->isVisible()
        && engine_->settings().boolean("close_to_tray", true);
    if (!closeToTray) {
        event->accept();
        return;
    }
    event->ignore();
    hide();
    if (!trayNoticeShown_) {
        trayNoticeShown_ = true;
        trayIcon_->showMessage(
            QStringLiteral("LinkDrop is still running"),
            QStringLiteral("Use the tray icon to reopen the window or quit."),
            QSystemTrayIcon::Information, 4000);
    }
}

void MainWindow::buildTray()
{
    QIcon icon = QIcon::fromTheme(QStringLiteral("linkdrop"));
    if (icon.isNull())
        icon = style()->standardIcon(QStyle::SP_ComputerIcon);
    setWindowIcon(icon);

    trayIcon_ = new QSystemTrayIcon(icon, this);
    trayIcon_->setToolTip(QStringLiteral("LinkDrop"));

    auto *menu = new QMenu(this);
    QAction *openAction = menu->addAction(QStringLiteral("Open LinkDrop"));
    QAction *quitAction = menu->addAction(QStringLiteral("Quit LinkDrop"));
    connect(openAction, &QAction::triggered, this, &MainWindow::showFromTray);
    connect(quitAction, &QAction::triggered, this, &MainWindow::quitFromTray);
    trayIcon_->setContextMenu(menu);
    connect(trayIcon_, &QSystemTrayIcon::activated, this,
            [this](QSystemTrayIcon::ActivationReason reason) {
                if (reason == QSystemTrayIcon::Trigger
                    || reason == QSystemTrayIcon::DoubleClick) {
                    showFromTray();
                }
            });
    trayIcon_->show();
}

void MainWindow::showFromTray()
{
    showNormal();
    raise();
    activateWindow();
}

void MainWindow::quitFromTray()
{
    forceQuit_ = true;
    qApp->quit();
}

void MainWindow::buildUi()
{
    auto *central = new QWidget(this);
    auto *layout = new QVBoxLayout(central);
    identityLabel_ = new QLabel(central);
    identityLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    statusLabel_ = new QLabel(QStringLiteral("Starting..."), central);
    layout->addWidget(identityLabel_);
    layout->addWidget(statusLabel_);

    auto *tabs = new QTabWidget(central);
    layout->addWidget(tabs, 1);

    auto *devices = new QWidget(tabs);
    auto *deviceLayout = new QHBoxLayout(devices);
    auto *pairedBox = new QGroupBox(QStringLiteral("Paired devices"), devices);
    auto *pairedLayout = new QVBoxLayout(pairedBox);
    pairedList_ = new QListWidget(pairedBox);
    pairedLayout->addWidget(pairedList_);
    auto *pairedButtons = new QHBoxLayout;
    auto *connectButton = new QPushButton(QStringLiteral("Connect"), pairedBox);
    auto *pairButton = new QPushButton(QStringLiteral("Pair"), pairedBox);
    auto *forgetButton = new QPushButton(QStringLiteral("Forget"), pairedBox);
    auto *clipboardButton = new QPushButton(QStringLiteral("Clipboard"), pairedBox);
    auto *fileButton = new QPushButton(QStringLiteral("Send file"), pairedBox);
    auto *phoneButtons = new QHBoxLayout;
    auto *ringButton = new QPushButton(QStringLiteral("Ring phone"), pairedBox);
    auto *stopRingButton = new QPushButton(QStringLiteral("Stop ringing"), pairedBox);
    auto *lockButton = new QPushButton(QStringLiteral("Lock phone"), pairedBox);
    pairedButtons->addWidget(connectButton);
    pairedButtons->addWidget(pairButton);
    pairedButtons->addWidget(forgetButton);
    pairedButtons->addWidget(clipboardButton);
    pairedButtons->addWidget(fileButton);
    phoneButtons->addWidget(ringButton);
    phoneButtons->addWidget(stopRingButton);
    phoneButtons->addWidget(lockButton);
    pairedLayout->addLayout(pairedButtons);
    pairedLayout->addLayout(phoneButtons);

    auto *nearbyBox = new QGroupBox(QStringLiteral("Nearby devices"), devices);
    auto *nearbyLayout = new QVBoxLayout(nearbyBox);
    discoveredList_ = new QListWidget(nearbyBox);
    nearbyLayout->addWidget(discoveredList_);
    auto *nearbyButtons = new QHBoxLayout;
    auto *nearbyPairButton = new QPushButton(QStringLiteral("Pair nearby"), nearbyBox);
    auto *refreshButton = new QPushButton(QStringLiteral("Refresh"), nearbyBox);
    nearbyButtons->addWidget(nearbyPairButton);
    nearbyButtons->addWidget(refreshButton);
    nearbyLayout->addLayout(nearbyButtons);
    deviceLayout->addWidget(pairedBox, 1);
    deviceLayout->addWidget(nearbyBox, 1);
    tabs->addTab(devices, QStringLiteral("Devices"));

    auto *messages = new QWidget(tabs);
    auto *messageLayout = new QVBoxLayout(messages);
    messageList_ = new QListWidget(messages);
    messageLayout->addWidget(messageList_, 1);
    auto *replyRow = new QHBoxLayout;
    replyEdit_ = new QLineEdit(messages);
    replyEdit_->setPlaceholderText(QStringLiteral("Reply text"));
    auto *replyButton = new QPushButton(QStringLiteral("Reply"), messages);
    auto *dismissButton = new QPushButton(QStringLiteral("Dismiss"), messages);
    replyRow->addWidget(replyEdit_, 1);
    replyRow->addWidget(replyButton);
    replyRow->addWidget(dismissButton);
    messageLayout->addLayout(replyRow);
    tabs->addTab(messages, QStringLiteral("Messages"));

    auto *settings = new QWidget(tabs);
    auto *settingsLayout = new QFormLayout(settings);
    clipboardCheck_ = new QCheckBox(QStringLiteral("Sync clipboard"), settings);
    settingsLayout->addRow(QStringLiteral("Clipboard"), clipboardCheck_);
    desktopNotifyCheck_ =
        new QCheckBox(QStringLiteral("Show phone notifications on this PC"), settings);
    settingsLayout->addRow(QStringLiteral("Notifications"), desktopNotifyCheck_);
    notificationSoundCheck_ =
        new QCheckBox(QStringLiteral("Play a sound for new notifications"), settings);
    settingsLayout->addRow(QStringLiteral("Notification sound"), notificationSoundCheck_);
    closeToTrayCheck_ = new QCheckBox(
        QStringLiteral("Keep running in the background when the window is closed"),
        settings);
    settingsLayout->addRow(QStringLiteral("Background"), closeToTrayCheck_);
    ringDurationSpin_ = new QSpinBox(settings);
    ringDurationSpin_->setRange(5, 600);
    ringDurationSpin_->setSuffix(QStringLiteral(" s"));
    settingsLayout->addRow(QStringLiteral("Ring duration"), ringDurationSpin_);
    settingsLayout->addRow(new QLabel(
        QStringLiteral("Messages are kept only in RAM and removed after reply/dismiss."),
        settings));
    tabs->addTab(settings, QStringLiteral("Settings"));

    log_ = new QPlainTextEdit(central);
    log_->setReadOnly(true);
    log_->setMaximumBlockCount(3000);
    tabs->addTab(log_, QStringLiteral("Activity"));

    setCentralWidget(central);

    connect(connectButton, &QPushButton::clicked, this, &MainWindow::connectSelected);
    connect(pairButton, &QPushButton::clicked, this, &MainWindow::pairSelected);
    connect(nearbyPairButton, &QPushButton::clicked, this, &MainWindow::pairSelected);
    connect(forgetButton, &QPushButton::clicked, this, &MainWindow::forgetSelected);
    connect(clipboardButton, &QPushButton::clicked, this, &MainWindow::sendClipboard);
    connect(fileButton, &QPushButton::clicked, this, &MainWindow::sendFile);
    connect(ringButton, &QPushButton::clicked, this, &MainWindow::ringSelected);
    connect(stopRingButton, &QPushButton::clicked, this,
            &MainWindow::stopRingingSelected);
    connect(lockButton, &QPushButton::clicked, this, &MainWindow::lockSelected);
    connect(replyButton, &QPushButton::clicked, this, &MainWindow::replySelected);
    connect(dismissButton, &QPushButton::clicked, this, &MainWindow::dismissSelected);
    connect(refreshButton, &QPushButton::clicked, this, &MainWindow::refreshDevices);
    connect(pairedList_, &QListWidget::itemDoubleClicked, this, &MainWindow::connectSelected);
    refreshTimer_ = new QTimer(this);
}

QString MainWindow::selectedUuid(QListWidget *list) const
{
    if (!list || !list->currentItem())
        return {};
    return list->currentItem()->data(Qt::UserRole).toString();
}

void MainWindow::refreshDevices()
{
    if (!engine_)
        return;
    const QString pairedSelection = selectedUuid(pairedList_);
    const QString nearbySelection = selectedUuid(discoveredList_);
    pairedList_->clear();
    discoveredList_->clear();

    for (const QJsonValue &value : engine_->peerStatus()) {
        const QJsonObject peer = value.toObject();
        auto *item = new QListWidgetItem(
            QStringLiteral("%1\n%2").arg(peer.value("name").toString(),
                                         peer.value("status").toString()),
            pairedList_);
        item->setData(Qt::UserRole, peer.value("uuid").toString());
        if (peer.value("uuid").toString() == pairedSelection)
            pairedList_->setCurrentItem(item);
    }
    for (const QJsonValue &value : engine_->unpairedDevices()) {
        const QJsonObject peer = value.toObject();
        auto *item = new QListWidgetItem(
            QStringLiteral("%1\nNearby via %2")
                .arg(peer.value("name").toString(),
                     peer.value("source").toString()),
            discoveredList_);
        item->setData(Qt::UserRole, peer.value("uuid").toString());
        if (peer.value("uuid").toString() == nearbySelection)
            discoveredList_->setCurrentItem(item);
    }
}

void MainWindow::refreshMessages()
{
    if (!engine_)
        return;
    const QString selected = selectedUuid(messageList_);
    messageList_->clear();
    for (const QString &messageId : engine_->messageIds()) {
        const QJsonObject record = engine_->message(messageId);
        QString heading = record.value("peer_name").toString();
        if (record.value("kind").toString() == QStringLiteral("sms"))
            heading += QStringLiteral(" • SMS from ") + record.value("sender").toString();
        else
            heading += QStringLiteral(" • ") + record.value("app_name").toString();
        const QString detail = QStringLiteral("%1\n%2")
                                   .arg(record.value("title").toString(),
                                        record.value("text").toString());
        auto *item = new QListWidgetItem(
            QStringLiteral("%1\n%2").arg(heading, detail), messageList_);
        item->setData(Qt::UserRole, messageId);
        if (messageId == selected)
            messageList_->setCurrentItem(item);
    }
}

void MainWindow::onEvent(const QString &name, const QJsonObject &data)
{
    appendLog(QStringLiteral("%1 %2")
                  .arg(name,
                       QString::fromUtf8(
                           QJsonDocument(data).toJson(QJsonDocument::Compact))));
    if (name == QStringLiteral("pairing_code")) {
        QMessageBox::information(
            this, QStringLiteral("Pairing code"),
            QStringLiteral("Confirm this code on the phone: %1")
                .arg(data.value("code").toString()));
    } else if (name == QStringLiteral("pairing_request")) {
        const QString uuid = data.value("uuid").toString();
        const auto answer = QMessageBox::question(
            this, QStringLiteral("Pairing request"),
            QStringLiteral("Pair with %1?\nCode: %2")
                .arg(data.value("name").toString(), data.value("code").toString()));
        engine_->confirmPair(uuid, answer == QMessageBox::Yes);
    } else if (name == QStringLiteral("connected")) {
        const QString uuid = data.value("uuid").toString();
        if (uuid == pendingPairUuid_) {
            pendingPairUuid_.clear();
            engine_->initiatePair(uuid);
        }
        refreshDevices();
    } else if (name == QStringLiteral("discovered") || name == QStringLiteral("paired")
               || name == QStringLiteral("unpaired") || name == QStringLiteral("disconnected")
               || name == QStringLiteral("peer_update") || name == QStringLiteral("peer_offline")
               || name == QStringLiteral("network_change")) {
        refreshDevices();
    } else if (name == QStringLiteral("notification") || name == QStringLiteral("sms")
               || name == QStringLiteral("message_removed")
               || name == QStringLiteral("reply_received")) {
        refreshMessages();
    } else if (name == QStringLiteral("clipboard")) {
        statusLabel_->setText(QStringLiteral("Clipboard received"));
    } else if (name == QStringLiteral("file_complete")) {
        statusLabel_->setText(
            QStringLiteral("File complete: ") + data.value("path").toString());
    } else if (name == QStringLiteral("command_result")) {
        const QString cmd = data.value("cmd").toString();
        const QString label = cmd == QStringLiteral("ring")
            ? QStringLiteral("Ring")
            : cmd == QStringLiteral("lock") ? QStringLiteral("Lock")
                                            : cmd;
        if (data.value("ok").toBool())
            statusLabel_->setText(label + QStringLiteral(" command accepted"));
        else
            statusLabel_->setText(label + QStringLiteral(" command failed: ")
                                  + data.value("error").toString());
    } else if (name == QStringLiteral("notification_action")) {
        const QString messageId = data.value("msg_id").toString();
        const QJsonObject record = engine_->message(messageId);
        if (data.value("action").toString() == QStringLiteral("reply")
            && !record.isEmpty()) {
            QString who = record.value("app_name").toString();
            if (who.isEmpty())
                who = record.value("sender").toString();
            if (who.isEmpty())
                who = record.value("peer_name").toString();
            bool ok = false;
            const QString text = QInputDialog::getMultiLineText(
                this, QStringLiteral("Reply"),
                QStringLiteral("Reply to %1").arg(who), {}, &ok);
            if (ok && !text.trimmed().isEmpty()) {
                if (engine_->replyTo(messageId, text))
                    statusLabel_->setText(QStringLiteral("Reply sent"));
                else
                    statusLabel_->setText(QStringLiteral("Reply failed"));
                refreshMessages();
            }
        }
    } else if (name == QStringLiteral("file_error") || name == QStringLiteral("security")
               || name == QStringLiteral("peer_error")
               || name == QStringLiteral("connection_failed")
               || name == QStringLiteral("handshake_failed")) {
        statusLabel_->setText(
            QStringLiteral("%1: %2").arg(name, data.value("message").toString()));
    } else if (name == QStringLiteral("started")) {
        statusLabel_->setText(
            QStringLiteral("Listening on port %1").arg(data.value("port").toInt()));
    }
}

void MainWindow::connectSelected()
{
    const QString uuid = selectedUuid(pairedList_);
    if (!uuid.isEmpty())
        engine_->connectToPeer(uuid);
}

void MainWindow::pairSelected()
{
    QString uuid = selectedUuid(discoveredList_);
    if (uuid.isEmpty())
        uuid = selectedUuid(pairedList_);
    if (uuid.isEmpty())
        return;
    if (engine_->peers().get(uuid)) {
        engine_->initiatePair(uuid);
        return;
    }
    pendingPairUuid_ = uuid;
    if (!engine_->connectToPeer(uuid))
        pendingPairUuid_.clear();
}

void MainWindow::forgetSelected()
{
    const QString uuid = selectedUuid(pairedList_);
    if (!uuid.isEmpty())
        engine_->forgetPeer(uuid);
}

void MainWindow::sendClipboard()
{
    bool ok = false;
    const QString text = QInputDialog::getMultiLineText(
        this, QStringLiteral("Send clipboard"), QStringLiteral("Text"), {}, &ok);
    if (ok && !text.isEmpty())
        engine_->sendClipboard(text);
}

void MainWindow::sendFile()
{
    const QString uuid = selectedUuid(pairedList_);
    if (uuid.isEmpty())
        return;
    const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("Send file"));
    if (!path.isEmpty() && !engine_->sendFile(uuid, path))
        statusLabel_->setText(QStringLiteral("Cannot send file: peer not connected"));
}

void MainWindow::ringSelected()
{
    const QString uuid = selectedUuid(pairedList_);
    if (uuid.isEmpty()) {
        statusLabel_->setText(QStringLiteral("Select a paired phone first"));
        return;
    }
    if (engine_->ringPhone(uuid, ringDurationSpin_->value()))
        statusLabel_->setText(QStringLiteral("Ring command sent"));
    else
        statusLabel_->setText(
            QStringLiteral("Cannot ring: phone offline or ring permission disabled"));
}

void MainWindow::stopRingingSelected()
{
    const QString uuid = selectedUuid(pairedList_);
    if (uuid.isEmpty()) {
        statusLabel_->setText(QStringLiteral("Select a paired phone first"));
        return;
    }
    if (engine_->stopRingingPhone(uuid))
        statusLabel_->setText(QStringLiteral("Stop-ring command sent"));
    else
        statusLabel_->setText(
            QStringLiteral("Cannot stop ringing: phone offline or ring permission disabled"));
}

void MainWindow::lockSelected()
{
    const QString uuid = selectedUuid(pairedList_);
    if (uuid.isEmpty()) {
        statusLabel_->setText(QStringLiteral("Select a paired phone first"));
        return;
    }
    if (engine_->lockPhone(uuid))
        statusLabel_->setText(QStringLiteral("Lock command sent"));
    else
        statusLabel_->setText(
            QStringLiteral("Cannot lock: phone offline or lock permission disabled"));
}

void MainWindow::replySelected()
{
    const QString messageId = selectedUuid(messageList_);
    const QString text = replyEdit_->text();
    if (messageId.isEmpty() || text.isEmpty())
        return;
    if (!engine_->replyTo(messageId, text))
        statusLabel_->setText(QStringLiteral("Reply failed"));
    replyEdit_->clear();
    refreshMessages();
}

void MainWindow::dismissSelected()
{
    const QString messageId = selectedUuid(messageList_);
    if (!messageId.isEmpty())
        engine_->dismissMessage(messageId);
    refreshMessages();
}

void MainWindow::appendLog(const QString &text)
{
    log_->appendPlainText(text);
}
