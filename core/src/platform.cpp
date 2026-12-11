#include "linkdrop/platform.h"

#include "desktop_notifier.h"

#include <QClipboard>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDateTime>
#include <QGuiApplication>
#include <QMimeData>
#include <QProcess>
#include <QStandardPaths>
#include <QStringList>
#include <QVariantMap>

namespace linkdrop {
namespace {

constexpr int kMaxClipboardBytes = 100 * 1024;

bool commandExists(const QString &name)
{
    return !QStandardPaths::findExecutable(name).isEmpty();
}

QByteArray runProcess(const QStringList &args, int timeoutMs = 2000,
                      const QByteArray &input = {})
{
    if (args.isEmpty())
        return {};
    QProcess process;
    process.start(args.first(), args.mid(1));
    if (!process.waitForStarted(1000))
        return {};
    if (!input.isEmpty())
        process.write(input);
    process.closeWriteChannel();
    if (!process.waitForFinished(timeoutMs))
        return {};
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
        return {};
    return process.readAllStandardOutput();
}

bool hasGraphicalSession()
{
    return !qEnvironmentVariableIsEmpty("DISPLAY")
        || !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY");
}

QString notificationSoundFile()
{
    for (const QString &name : {QStringLiteral("message-new-instant.oga"),
                                QStringLiteral("message.oga")}) {
        const QString path = QStandardPaths::locate(
            QStandardPaths::GenericDataLocation,
            QStringLiteral("sounds/freedesktop/stereo/") + name);
        if (!path.isEmpty())
            return path;
    }
    return {};
}

} // namespace

ClipboardData readClipboard()
{
    ClipboardData result;
    if (auto *application =
            qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        QClipboard *clipboard = application->clipboard();
        if (clipboard) {
            const QMimeData *mime = clipboard->mimeData(QClipboard::Clipboard);
            if (mime) {
                result.sensitive =
                    mime->hasFormat(QStringLiteral("x-kde-passwordManagerHint"))
                    || mime->hasFormat(
                        QStringLiteral("application/x-kde-passwordManagerHint"));
            }
            result.text = clipboard->text(QClipboard::Clipboard);
            if (!result.text.isEmpty()
                && result.text.toUtf8().size() <= kMaxClipboardBytes) {
                result.valid = true;
            }
            return result;
        }
    }

    if (commandExists(QStringLiteral("wl-paste"))) {
        const QByteArray types = runProcess({"wl-paste", "--list-types"}, 1500);
        result.sensitive = types.toLower().contains("passwordmanagerhint");
        const QByteArray text = runProcess({"wl-paste", "--no-newline"}, 1500);
        if (text.size() <= kMaxClipboardBytes) {
            result.text = QString::fromUtf8(text);
            result.valid = true;
            return result;
        }
        return result;
    }

    if (commandExists(QStringLiteral("xclip"))
        && (!qEnvironmentVariableIsEmpty("DISPLAY") || result.text.isEmpty())) {
        const QByteArray targets =
            runProcess({"xclip", "-selection", "clipboard", "-t", "TARGETS", "-o"}, 1500);
        result.sensitive = targets.toLower().contains("passwordmanagerhint");
        const QByteArray text =
            runProcess({"xclip", "-selection", "clipboard", "-o"}, 1500);
        if (text.size() <= kMaxClipboardBytes) {
            result.text = QString::fromUtf8(text);
            result.valid = true;
            return result;
        }
        return result;
    }

    if (commandExists(QStringLiteral("xsel")) && !qEnvironmentVariableIsEmpty("DISPLAY")) {
        const QByteArray text = runProcess({"xsel", "-b", "-o"}, 1500);
        if (text.size() <= kMaxClipboardBytes) {
            result.text = QString::fromUtf8(text);
            result.valid = true;
            return result;
        }
    }
    return result;
}

bool writeClipboard(const QString &text)
{
    const QByteArray raw = text.toUtf8();
    if (raw.isEmpty() || raw.size() > kMaxClipboardBytes)
        return false;
    if (auto *application =
            qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        if (QClipboard *clipboard = application->clipboard()) {
            clipboard->setText(text, QClipboard::Clipboard);
            return true;
        }
    }
    if (commandExists(QStringLiteral("wl-copy"))
        && !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")) {
        QProcess process;
        process.start(QStringLiteral("wl-copy"), {});
        if (process.waitForStarted(1000)) {
            process.write(raw);
            process.closeWriteChannel();
            if (process.waitForFinished(2000) && process.exitCode() == 0)
                return true;
        }
    }
    if (commandExists(QStringLiteral("xclip")) && !qEnvironmentVariableIsEmpty("DISPLAY")) {
        QProcess process;
        process.start(QStringLiteral("xclip"), {"-selection", "clipboard", "-i"});
        if (process.waitForStarted(1000)) {
            process.write(raw);
            process.closeWriteChannel();
            if (process.waitForFinished(2000) && process.exitCode() == 0)
                return true;
        }
    }
    if (commandExists(QStringLiteral("xsel")) && !qEnvironmentVariableIsEmpty("DISPLAY")) {
        QProcess process;
        process.start(QStringLiteral("xsel"), {"-b", "-i"});
        if (process.waitForStarted(1000)) {
            process.write(raw);
            process.closeWriteChannel();
            if (process.waitForFinished(2000) && process.exitCode() == 0)
                return true;
        }
    }
    return false;
}

bool playNotificationSound()
{
    const QString sound = notificationSoundFile();
    if (!sound.isEmpty()) {
        for (const QString &program : {QStringLiteral("pw-play"),
                                       QStringLiteral("paplay")}) {
            if (commandExists(program)
                && QProcess::startDetached(program, QStringList{sound})) {
                return true;
            }
        }
    }
    if (commandExists(QStringLiteral("canberra-gtk-play"))) {
        if (QProcess::startDetached(
                QStringLiteral("canberra-gtk-play"),
                {QStringLiteral("-i"), QStringLiteral("message-new-instant"),
                 QStringLiteral("-d"), QStringLiteral("LinkDrop notification")})) {
            return true;
        }
    }
    if (!sound.isEmpty() && commandExists(QStringLiteral("ffplay"))) {
        return QProcess::startDetached(
            QStringLiteral("ffplay"),
            {QStringLiteral("-nodisp"), QStringLiteral("-autoexit"),
             QStringLiteral("-loglevel"), QStringLiteral("quiet"), sound});
    }
    return false;
}

bool sendDesktopNotification(const QString &title, const QString &body,
                             const QString &appName, const QStringList &actions,
                             NotificationActionHandler onAction, bool playSound)
{
    QVariantMap hints;
    hints.insert(QStringLiteral("desktop-entry"), QStringLiteral("linkdrop"));
    hints.insert(QStringLiteral("urgency"), 1);
    hints.insert(QStringLiteral("category"), QStringLiteral("im.received"));
    hints.insert(QStringLiteral("suppress-sound"), true);

    QStringList notificationActions = actions;
    if (notificationActions.size() % 2 != 0)
        notificationActions.removeLast();

    QDBusMessage message = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.Notifications"),
        QStringLiteral("/org/freedesktop/Notifications"),
        QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("Notify"));
    message.setArguments({
        appName,
        static_cast<uint>(0),
        QStringLiteral("linkdrop"),
        title.left(200),
        body.left(4000),
        notificationActions,
        hints,
        8000,
    });
    const QDBusMessage reply =
        QDBusConnection::sessionBus().call(message, QDBus::Block, 2500);
    if (reply.type() == QDBusMessage::ReplyMessage) {
        if (onAction && !notificationActions.isEmpty()) {
            const quint32 id = reply.arguments().value(0).toUInt();
            DesktopNotificationRouter::instance().watch(id, std::move(onAction));
        }
        if (playSound)
            playNotificationSound();
        return true;
    }

    if (!commandExists(QStringLiteral("notify-send")) || !hasGraphicalSession())
        return false;
    QProcess process;
    process.start(QStringLiteral("notify-send"),
                  {"-a", appName, "-i", "linkdrop", "-t", "5000", "--",
                   title.left(200), body.left(4000)});
    if (!process.waitForFinished(3000))
        return false;
    const bool delivered =
        process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
    if (delivered && playSound)
        playNotificationSound();
    return delivered;
}

QPair<bool, QString> lockPc()
{
    const QList<QStringList> candidates{
        {QStringLiteral("loginctl"), QStringLiteral("lock-session")},
        {QStringLiteral("xdg-screensaver"), QStringLiteral("lock")},
        {QStringLiteral("gnome-screensaver-command"), QStringLiteral("-l")},
        {QStringLiteral("dbus-send"), QStringLiteral("--session"), QStringLiteral("--type=method_call"),
         QStringLiteral("--dest=org.freedesktop.ScreenSaver"),
         QStringLiteral("/org/freedesktop/ScreenSaver"),
         QStringLiteral("org.freedesktop.ScreenSaver.Lock")},
    };
    QStringList errors;
    for (const QStringList &command : candidates) {
        if (!commandExists(command.first()))
            continue;
        QProcess process;
        process.start(command.first(), command.mid(1));
        if (!process.waitForFinished(4000)) {
            errors.append(command.first() + QStringLiteral(": timeout"));
            continue;
        }
        if (process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0)
            return {true, {}};
        errors.append(command.first() + QStringLiteral(": exit ")
                      + QString::number(process.exitCode()));
    }
    return {false, errors.isEmpty() ? QStringLiteral("no lock command available")
                                    : errors.join(QStringLiteral("; "))};
}

bool playFindSound()
{
    const QStringList programs{QStringLiteral("canberra-gtk-play"),
                               QStringLiteral("paplay")};
    for (const QString &program : programs) {
        if (!commandExists(program))
            continue;
        QStringList args;
        if (program == QStringLiteral("canberra-gtk-play"))
            args << QStringLiteral("-i") << QStringLiteral("alarm-clock-elapsed");
        else
            args << QStringLiteral("/usr/share/sounds/freedesktop/stereo/"
                                   "alarm-clock-elapsed.oga");
        const bool started = QProcess::startDetached(program, args);
        if (started)
            return true;
    }
    return false;
}

PcRinger::PcRinger(QObject *parent)
    : QObject(parent)
{
    timer_.setInterval(2000);
    connect(&timer_, &QTimer::timeout, this, [this] {
        if (QDateTime::currentMSecsSinceEpoch() >= deadlineMs_) {
            stop();
            return;
        }
        playFindSound();
    });
}

void PcRinger::start(int durationSeconds)
{
    stop();
    deadlineMs_ = QDateTime::currentMSecsSinceEpoch()
        + static_cast<qint64>(qMax(1, durationSeconds)) * 1000;
    playFindSound();
    timer_.start();
}

void PcRinger::stop()
{
    timer_.stop();
}

} // namespace linkdrop
