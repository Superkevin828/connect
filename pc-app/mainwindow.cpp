#include "mainwindow.h"

#include "linkdrop/engine.h"
#include "linkdrop/mirror/mirror_receiver.h"
#include "linkdrop/settings.h"
#include "mirror_viewer.h"

#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QColor>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPixmap>
#include <QPushButton>
#include <QSizePolicy>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyle>
#include <QSystemTrayIcon>
#include <QTabWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

using namespace linkdrop;

namespace {

QPixmap statusDot(const QColor &color, int diameter = 14)
{
    QPixmap pixmap(diameter, diameter);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.drawEllipse(1, 1, diameter - 2, diameter - 2);
    return pixmap;
}

bool isConnected(const QJsonObject &peer)
{
    return !peer.value("transports").toArray().isEmpty();
}

QString friendlyStatus(const QJsonObject &peer)
{
    QString status = peer.value("status").toString();
    status.replace(QStringLiteral("- searching..."),
                   QStringLiteral("– searching…"));
    return status;
}

QIcon actionIcon(const QString &themeName, QStyle::StandardPixmap fallback)
{
    const QIcon themed = QIcon::fromTheme(themeName);
    if (!themed.isNull())
        return themed;
    return QApplication::style()->standardIcon(fallback);
}

} // namespace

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
    clipboardCheck_->setChecked(
        engine_->settings().boolean("clipboard_auto_send", false));
    connect(clipboardCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        engine_->setClipboardAutoSend(checked);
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

    mirrorViewer_ = new MirrorViewer(this);
    connect(mirrorViewer_, &MirrorViewer::stopRequested, this,
            [this](const QString &uuid) { engine_->stopMirror(uuid); });
    if (MirrorReceiver *mirror = engine_->mirrorReceiver()) {
        connect(mirror, &MirrorReceiver::offerReceived, this,
                [this](const QString &uuid, const QString &name,
                       const QJsonObject &) {
                    if (mirrorViewer_->isStreaming()) {
                        engine_->rejectMirror(uuid, QStringLiteral("busy"));
                        return;
                    }
                    QMessageBox prompt(
                        QMessageBox::Question, QStringLiteral("Screen mirroring"),
                        QStringLiteral("%1 wants to show you its screen. Accept?")
                            .arg(name.isEmpty() ? QStringLiteral("This phone") : name),
                        QMessageBox::NoButton, this);
                    QPushButton *accept = prompt.addButton(
                        QStringLiteral("Accept"), QMessageBox::AcceptRole);
                    prompt.addButton(QStringLiteral("Reject"), QMessageBox::RejectRole);
                    auto *always = new QCheckBox(
                        QStringLiteral("Always allow this phone"), &prompt);
                    prompt.setCheckBox(always);
                    prompt.exec();
                    if (prompt.clickedButton() == accept)
                        engine_->acceptMirror(uuid, always->isChecked());
                    else
                        engine_->rejectMirror(uuid, QStringLiteral("user_rejected"));
                });
        connect(mirror, &MirrorReceiver::started, this,
                [this](const QString &uuid, const QString &name,
                       const QJsonObject &offer) {
                    mirrorViewer_->startSession(uuid, name, offer);
                    statusLabel_->setText(QStringLiteral("Mirroring ") + name);
                    updateCurrentDeviceUi();
                });
        connect(mirror, &MirrorReceiver::stopped, this,
                [this](const QString &uuid, const QString &reason) {
                    if (mirrorViewer_->isStreaming()
                        && mirrorViewer_->peerUuid() == uuid) {
                        mirrorViewer_->stopSession(reason);
                    }
                    statusLabel_->setText(QStringLiteral("Mirror stopped: ") + reason);
                    updateCurrentDeviceUi();
                });
        connect(mirror, &MirrorReceiver::errorOccurred, this,
                [this](const QString &, const QString &message) {
                    statusLabel_->setText(QStringLiteral("Mirror error: ") + message);
                });
        connect(mirror, &MirrorReceiver::videoFrame, mirrorViewer_,
                &MirrorViewer::enqueueVideo);
        connect(mirror, &MirrorReceiver::audioFrame, mirrorViewer_,
                &MirrorViewer::enqueueAudio);
        connect(mirror, &MirrorReceiver::framesDropped, mirrorViewer_,
                &MirrorViewer::notifyFramesDropped);
    }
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
    layout->setContentsMargins(18, 16, 18, 16);
    layout->setSpacing(10);

    identityLabel_ = new QLabel(central);
    identityLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    statusLabel_ = new QLabel(QStringLiteral("Starting..."), central);
    layout->addWidget(identityLabel_);
    layout->addWidget(statusLabel_);

    auto *tabs = new QTabWidget(central);
    layout->addWidget(tabs, 1);

    auto *devices = new QWidget(tabs);
    auto *devicesLayout = new QVBoxLayout(devices);
    devicesLayout->setContentsMargins(0, 0, 0, 0);
    devicesStack_ = new QStackedWidget(devices);
    devicesStack_->setObjectName(QStringLiteral("devicesStack"));
    devicesLayout->addWidget(devicesStack_);

    auto *listPage = new QWidget(devicesStack_);
    auto *deviceLayout = new QHBoxLayout(listPage);
    deviceLayout->setContentsMargins(0, 0, 0, 0);
    deviceLayout->setSpacing(14);

    auto *pairedBox = new QGroupBox(QStringLiteral("Paired devices"), listPage);
    auto *pairedLayout = new QVBoxLayout(pairedBox);
    pairedList_ = new QListWidget(pairedBox);
    pairedList_->setObjectName(QStringLiteral("pairedDevicesList"));
    pairedList_->setSpacing(4);
    pairedList_->setIconSize(QSize(16, 16));
    pairedLayout->addWidget(pairedList_, 1);
    auto *pairedHint = new QLabel(
        QStringLiteral("Select a paired device to open its action page."), pairedBox);
    pairedHint->setObjectName(QStringLiteral("hintLabel"));
    pairedHint->setWordWrap(true);
    pairedLayout->addWidget(pairedHint);

    auto *nearbyBox = new QGroupBox(QStringLiteral("Nearby devices"), listPage);
    auto *nearbyLayout = new QVBoxLayout(nearbyBox);
    discoveredList_ = new QListWidget(nearbyBox);
    discoveredList_->setObjectName(QStringLiteral("nearbyDevicesList"));
    discoveredList_->setSpacing(4);
    nearbyLayout->addWidget(discoveredList_, 1);
    auto *nearbyButtons = new QHBoxLayout;
    auto *nearbyPairButton = new QPushButton(QStringLiteral("Pair nearby"), nearbyBox);
    nearbyPairButton->setObjectName(QStringLiteral("pairNearbyButton"));
    auto *refreshButton = new QPushButton(QStringLiteral("Refresh"), nearbyBox);
    refreshButton->setObjectName(QStringLiteral("refreshNearbyButton"));
    nearbyButtons->addWidget(nearbyPairButton, 1);
    nearbyButtons->addWidget(refreshButton, 1);
    nearbyLayout->addLayout(nearbyButtons);

    deviceLayout->addWidget(pairedBox, 1);
    deviceLayout->addWidget(nearbyBox, 1);
    devicesStack_->addWidget(listPage);

    auto *detailPage = new QWidget(devicesStack_);
    detailPage->setObjectName(QStringLiteral("deviceDetailPage"));
    auto *detailLayout = new QVBoxLayout(detailPage);
    detailLayout->setContentsMargins(4, 4, 4, 4);
    detailLayout->setSpacing(14);

    auto *detailHeader = new QHBoxLayout;
    detailHeader->setSpacing(16);
    auto *backButton = new QPushButton(QStringLiteral("← Back"), detailPage);
    backButton->setObjectName(QStringLiteral("backButton"));
    backButton->setToolTip(QStringLiteral("Back to the device list"));
    detailHeader->addWidget(backButton, 0, Qt::AlignTop);

    auto *headerText = new QVBoxLayout;
    headerText->setSpacing(2);
    detailNameLabel_ = new QLabel(QStringLiteral("Device"), detailPage);
    detailNameLabel_->setObjectName(QStringLiteral("deviceNameLabel"));
    detailNameLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *detailStatusRow = new QHBoxLayout;
    detailStatusRow->setSpacing(8);
    detailDotLabel_ = new QLabel(QStringLiteral("●"), detailPage);
    detailDotLabel_->setObjectName(QStringLiteral("deviceStatusDot"));
    detailDotLabel_->setMinimumWidth(24);
    detailStatusLabel_ = new QLabel(QStringLiteral("Disconnected"), detailPage);
    detailStatusLabel_->setObjectName(QStringLiteral("deviceStatusLabel"));
    detailStatusRow->addWidget(detailDotLabel_);
    detailStatusRow->addWidget(detailStatusLabel_, 1);
    headerText->addWidget(detailNameLabel_);
    headerText->addLayout(detailStatusRow);
    detailHeader->addLayout(headerText, 1);
    detailLayout->addLayout(detailHeader);

    auto *actionGrid = new QGridLayout;
    actionGrid->setContentsMargins(0, 4, 0, 0);
    actionGrid->setHorizontalSpacing(14);
    actionGrid->setVerticalSpacing(14);
    auto addAction = [&](const QString &objectName, const QString &text,
                         const QIcon &icon, auto slot, bool danger = false) {
        auto *button = new QToolButton(detailPage);
        button->setObjectName(objectName);
        button->setText(text);
        button->setIcon(icon);
        button->setIconSize(QSize(36, 36));
        button->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
        button->setProperty("deviceAction", true);
        button->setProperty("danger", danger);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        button->setMinimumSize(160, 100);
        connect(button, &QToolButton::clicked, this, slot);
        return button;
    };

    connectActionButton_ = addAction(
        QStringLiteral("connectDeviceButton"), QStringLiteral("Connect"),
        actionIcon(QStringLiteral("network-wired"), QStyle::SP_DriveNetIcon),
        &MainWindow::connectCurrentDevice);
    fileActionButton_ = addAction(
        QStringLiteral("sendFileButton"), QStringLiteral("Send file"),
        actionIcon(QStringLiteral("document-send"), QStyle::SP_FileIcon),
        &MainWindow::sendFileToCurrent);
    clipboardActionButton_ = addAction(
        QStringLiteral("clipboardButton"), QStringLiteral("Clipboard"),
        actionIcon(QStringLiteral("edit-paste"), QStyle::SP_DialogSaveButton),
        &MainWindow::sendClipboardToCurrent);
    ringActionButton_ = addAction(
        QStringLiteral("ringPhoneButton"), QStringLiteral("Ring phone"),
        actionIcon(QStringLiteral("phone"), QStyle::SP_MediaVolume),
        &MainWindow::ringCurrentDevice);
    stopRingActionButton_ = addAction(
        QStringLiteral("stopRingingButton"), QStringLiteral("Stop ringing"),
        actionIcon(QStringLiteral("media-playback-stop"), QStyle::SP_MediaStop),
        &MainWindow::stopRingingCurrent);
    stopMirrorActionButton_ = addAction(
        QStringLiteral("stopMirrorButton"), QStringLiteral("STOP MIRROR"),
        actionIcon(QStringLiteral("media-playback-stop"), QStyle::SP_MediaStop),
        &MainWindow::stopMirrorCurrent, true);
    lockActionButton_ = addAction(
        QStringLiteral("lockPhoneButton"), QStringLiteral("Lock phone"),
        actionIcon(QStringLiteral("system-lock-screen"), QStyle::SP_DialogApplyButton),
        &MainWindow::lockCurrentDevice);
    pairActionButton_ = addAction(
        QStringLiteral("pairDeviceButton"), QStringLiteral("Pair / Re-pair"),
        actionIcon(QStringLiteral("emblem-synchronizing"), QStyle::SP_BrowserReload),
        &MainWindow::pairCurrentDevice);
    forgetActionButton_ = addAction(
        QStringLiteral("forgetDeviceButton"), QStringLiteral("Forget device"),
        actionIcon(QStringLiteral("edit-delete"), QStyle::SP_TrashIcon),
        &MainWindow::forgetCurrentDevice, true);

    QList<QToolButton *> actionButtons{
        connectActionButton_, fileActionButton_, clipboardActionButton_,
        ringActionButton_,    stopRingActionButton_, stopMirrorActionButton_,
        lockActionButton_,
        pairActionButton_,    forgetActionButton_,
    };
    for (int index = 0; index < actionButtons.size(); ++index)
        actionGrid->addWidget(actionButtons.at(index), index / 3, index % 3);
    for (int column = 0; column < 3; ++column)
        actionGrid->setColumnStretch(column, 1);
    detailLayout->addLayout(actionGrid, 1);

    deviceResultLabel_ = new QLabel(detailPage);
    deviceResultLabel_->setObjectName(QStringLiteral("deviceResultLabel"));
    deviceResultLabel_->setWordWrap(true);
    deviceResultLabel_->setMinimumHeight(44);
    detailLayout->addWidget(deviceResultLabel_);
    devicesStack_->addWidget(detailPage);
    devicesStack_->setCurrentIndex(0);

    tabs->addTab(devices, QStringLiteral("Devices"));

    auto *messages = new QWidget(tabs);
    auto *messageLayout = new QVBoxLayout(messages);
    messageLayout->setSpacing(12);
    messageList_ = new QListWidget(messages);
    messageList_->setObjectName(QStringLiteral("messageList"));
    messageList_->setSpacing(4);
    messageLayout->addWidget(messageList_, 1);
    auto *replyRow = new QHBoxLayout;
    replyRow->setSpacing(10);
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
    settingsLayout->setHorizontalSpacing(28);
    settingsLayout->setVerticalSpacing(14);
    clipboardCheck_ = new QCheckBox(
        QStringLiteral("Send copied text automatically"), settings);
    clipboardCheck_->setObjectName(QStringLiteral("clipboardAutoSendCheck"));
    clipboardCheck_->setToolTip(
        QStringLiteral("Off by default to avoid background clipboard polling"));
    settingsLayout->addRow(QStringLiteral("Auto-send clipboard"), clipboardCheck_);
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
    log_->setObjectName(QStringLiteral("activityLog"));
    log_->setReadOnly(true);
    log_->setMaximumBlockCount(3000);
    tabs->addTab(log_, QStringLiteral("Activity"));

    setCentralWidget(central);

    connect(backButton, &QPushButton::clicked, this, &MainWindow::showDeviceList);
    connect(pairedList_, &QListWidget::itemClicked, this, &MainWindow::openDeviceDetail);
    connect(nearbyPairButton, &QPushButton::clicked, this, &MainWindow::pairSelected);
    connect(refreshButton, &QPushButton::clicked, this, &MainWindow::refreshDevices);
    connect(replyButton, &QPushButton::clicked, this, &MainWindow::replySelected);
    connect(dismissButton, &QPushButton::clicked, this, &MainWindow::dismissSelected);
    refreshTimer_ = new QTimer(this);
}

QString MainWindow::selectedUuid(QListWidget *list) const
{
    if (!list || !list->currentItem())
        return {};
    return list->currentItem()->data(Qt::UserRole).toString();
}

QJsonObject MainWindow::deviceStatus(const QString &uuid) const
{
    if (!engine_ || uuid.isEmpty())
        return {};
    for (const QJsonValue &value : engine_->peerStatus()) {
        const QJsonObject peer = value.toObject();
        if (peer.value("uuid").toString() == uuid)
            return peer;
    }
    return {};
}

void MainWindow::openDeviceDetail(QListWidgetItem *item)
{
    if (!item || !devicesStack_)
        return;
    currentDeviceUuid_ = item->data(Qt::UserRole).toString();
    detailStateInitialized_ = false;
    updateCurrentDeviceUi();
    devicesStack_->setCurrentIndex(1);
}

void MainWindow::showDeviceList()
{
    currentDeviceUuid_.clear();
    currentDeviceConnected_ = false;
    detailStateInitialized_ = false;
    if (devicesStack_)
        devicesStack_->setCurrentIndex(0);
}

void MainWindow::setDeviceResult(const QString &text)
{
    if (deviceResultLabel_)
        deviceResultLabel_->setText(text);
}

void MainWindow::updateCurrentDeviceUi()
{
    if (!devicesStack_ || currentDeviceUuid_.isEmpty())
        return;
    const QJsonObject peer = deviceStatus(currentDeviceUuid_);
    if (peer.isEmpty()) {
        showDeviceList();
        return;
    }

    const QString name = peer.value("name").toString();
    const bool connected = isConnected(peer);
    detailNameLabel_->setText(name.isEmpty() ? QStringLiteral("Device") : name);
    detailStatusLabel_->setText(friendlyStatus(peer));
    detailDotLabel_->setPixmap(statusDot(connected ? QColor(QStringLiteral("#22c55e"))
                                                  : QColor(QStringLiteral("#8b9098")),
                                        18));
    detailDotLabel_->setToolTip(connected ? QStringLiteral("Connected")
                                          : QStringLiteral("Disconnected"));

    if (!detailStateInitialized_) {
        detailStateInitialized_ = true;
        setDeviceResult(connected
                            ? QStringLiteral("Choose an action for this device.")
                            : QStringLiteral("Connect to this device to enable actions "
                                             "that need a connection."));
    } else if (connected != currentDeviceConnected_) {
        setDeviceResult(connected
                            ? QStringLiteral("Connected. Choose an action.")
                            : QStringLiteral("Disconnected. Connect to enable actions "
                                             "that need a connection."));
    }
    currentDeviceConnected_ = connected;

    const auto setAction = [](QToolButton *button, bool enabled, const QString &tip) {
        button->setEnabled(enabled);
        button->setToolTip(tip);
    };
    const QString connectTip =
        connected ? QStringLiteral("Reconnect to this device")
                  : QStringLiteral("Connect to this device");
    const QString needsConnection =
        QStringLiteral("Connect to this device first.");
    setAction(connectActionButton_, true, connectTip);
    setAction(fileActionButton_, connected,
              connected ? QStringLiteral("Send a file to this device")
                        : needsConnection);
    setAction(clipboardActionButton_, connected,
              connected ? QStringLiteral("Send text to this device")
                        : needsConnection);
    setAction(ringActionButton_, connected,
              connected ? QStringLiteral("Make this phone ring") : needsConnection);
    setAction(stopRingActionButton_, connected,
              connected ? QStringLiteral("Stop the phone ringing") : needsConnection);
    const bool mirrorActive = engine_ && engine_->mirrorReceiver()
        && engine_->mirrorReceiver()->isActive()
        && engine_->mirrorReceiver()->activePeer() == currentDeviceUuid_;
    stopMirrorActionButton_->setVisible(mirrorActive);
    setAction(stopMirrorActionButton_, mirrorActive,
              QStringLiteral("Stop screen mirroring on this phone"));
    setAction(lockActionButton_, connected,
              connected ? QStringLiteral("Lock this phone") : needsConnection);
    setAction(pairActionButton_, connected,
              connected ? QStringLiteral("Pair or re-pair this device")
                        : QStringLiteral("Connect before pairing."));
    setAction(forgetActionButton_, true, QStringLiteral("Forget this device"));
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
                                         friendlyStatus(peer)),
            pairedList_);
        item->setData(Qt::UserRole, peer.value("uuid").toString());
        item->setIcon(QIcon(statusDot(isConnected(peer)
                                          ? QColor(QStringLiteral("#22c55e"))
                                          : QColor(QStringLiteral("#8b9098")))));
        item->setSizeHint(QSize(0, qMax(64, item->sizeHint().height() + 16)));
        item->setToolTip(QStringLiteral("Open actions for %1")
                             .arg(peer.value("name").toString()));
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
        item->setSizeHint(QSize(0, qMax(64, item->sizeHint().height() + 12)));
        if (peer.value("uuid").toString() == nearbySelection)
            discoveredList_->setCurrentItem(item);
    }

    if (!currentDeviceUuid_.isEmpty()) {
        if (deviceStatus(currentDeviceUuid_).isEmpty())
            showDeviceList();
        else
            updateCurrentDeviceUi();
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

void MainWindow::connectCurrentDevice()
{
    if (!engine_ || currentDeviceUuid_.isEmpty())
        return;
    const QString name = deviceStatus(currentDeviceUuid_).value("name").toString();
    if (engine_->connectToPeer(currentDeviceUuid_))
        setDeviceResult(QStringLiteral("Connecting to %1…")
                            .arg(name.isEmpty() ? QStringLiteral("device") : name));
    else
        setDeviceResult(QStringLiteral("Could not start connecting to this device."));
    updateCurrentDeviceUi();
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

void MainWindow::pairCurrentDevice()
{
    if (!engine_ || currentDeviceUuid_.isEmpty())
        return;
    if (engine_->peers().get(currentDeviceUuid_)) {
        engine_->initiatePair(currentDeviceUuid_);
        setDeviceResult(QStringLiteral("Pairing request sent."));
        return;
    }
    pendingPairUuid_ = currentDeviceUuid_;
    if (!engine_->connectToPeer(currentDeviceUuid_)) {
        pendingPairUuid_.clear();
        setDeviceResult(QStringLiteral("Could not start pairing."));
    } else {
        setDeviceResult(QStringLiteral("Connecting before pairing…"));
    }
}

void MainWindow::forgetCurrentDevice()
{
    if (!engine_ || currentDeviceUuid_.isEmpty())
        return;
    const QString name = deviceStatus(currentDeviceUuid_).value("name").toString();
    if (QMessageBox::question(
            this, QStringLiteral("Forget device"),
            QStringLiteral("Forget %1? You will need to pair it again.")
                .arg(name.isEmpty() ? QStringLiteral("this device") : name),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
        != QMessageBox::Yes) {
        return;
    }
    engine_->forgetPeer(currentDeviceUuid_);
    showDeviceList();
    statusLabel_->setText(QStringLiteral("Device forgotten"));
}

void MainWindow::sendClipboardToCurrent()
{
    if (!engine_ || currentDeviceUuid_.isEmpty())
        return;
    bool ok = false;
    const QString text = QInputDialog::getMultiLineText(
        this, QStringLiteral("Send clipboard"), QStringLiteral("Text"), {}, &ok);
    if (ok && !text.isEmpty()) {
        if (engine_->sendClipboard(text, currentDeviceUuid_))
            setDeviceResult(QStringLiteral("Clipboard sent."));
        else
            setDeviceResult(QStringLiteral("Could not send text to this device."));
    }
}

void MainWindow::sendFileToCurrent()
{
    if (!engine_ || currentDeviceUuid_.isEmpty())
        return;
    const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("Send file"));
    if (path.isEmpty())
        return;
    if (engine_->sendFile(currentDeviceUuid_, path))
        setDeviceResult(QStringLiteral("Sending %1…").arg(QFileInfo(path).fileName()));
    else
        setDeviceResult(QStringLiteral("Cannot send file: peer not connected."));
}

void MainWindow::ringCurrentDevice()
{
    if (!engine_ || currentDeviceUuid_.isEmpty())
        return;
    if (engine_->ringPhone(currentDeviceUuid_, ringDurationSpin_->value()))
        setDeviceResult(QStringLiteral("Ring command sent."));
    else
        setDeviceResult(
            QStringLiteral("Cannot ring: phone offline or ring permission disabled."));
}

void MainWindow::stopRingingCurrent()
{
    if (!engine_ || currentDeviceUuid_.isEmpty())
        return;
    if (engine_->stopRingingPhone(currentDeviceUuid_))
        setDeviceResult(QStringLiteral("Stop-ring command sent."));
    else
        setDeviceResult(QStringLiteral(
            "Cannot stop ringing: phone offline or ring permission disabled."));
}

void MainWindow::stopMirrorCurrent()
{
    if (!engine_ || currentDeviceUuid_.isEmpty())
        return;
    if (engine_->stopMirror(currentDeviceUuid_))
        setDeviceResult(QStringLiteral("Screen mirroring stopped."));
}

void MainWindow::lockCurrentDevice()
{
    if (!engine_ || currentDeviceUuid_.isEmpty())
        return;
    if (engine_->lockPhone(currentDeviceUuid_))
        setDeviceResult(QStringLiteral("Lock command sent."));
    else
        setDeviceResult(
            QStringLiteral("Cannot lock: phone offline or lock permission disabled."));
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
