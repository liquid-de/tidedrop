// SPDX-License-Identifier: GPL-3.0-or-later
// tidedropd: the TideDrop daemon. Run without arguments it stays in the background; given files
// (with or without --send; Explorer's Send to passes them bare) it hands them to the running
// daemon, starting one if needed; --join sets it up. On Linux the daemon is the systemd user
// service tidedrop.service (tidedropd --service): run otherwise, tidedropd starts the service
// through D-Bus and hands the request over.
#include "crypto.h"
#include "daemon.h"
#include "l10n.h"
#include "tray.h"
#include "version.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QTextStream>
#include <QTimer>
#include <QUrl>

#if TIDEDROP_KDE
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDBusReply>

#include <KAboutData>
#else
#include "icons.h"
#include "instance.h"

#include <QJsonArray>
#endif

#ifdef Q_OS_WIN
#include "winshell.h"

#include <windows.h>

#include <cstdio>
#endif

using namespace Qt::Literals::StringLiterals;

namespace
{
#if TIDEDROP_KDE
const auto Service = u"org.kde.tidedrop"_s;
const auto Path = u"/TideDrop"_s;
#endif

// A file:// URL or a path, relative to where tidedropd was started.
QString absolutePath(const QString &arg)
{
    const QUrl url(arg);
    if (url.isLocalFile())
        return url.toLocalFile();
    return QFileInfo(QDir::current(), QDir::fromNativeSeparators(arg)).absoluteFilePath();
}

#if TIDEDROP_KDE
// Has D-Bus start the daemon (with systemd: tidedrop.service) and waits until it's on the bus.
bool activate(const QDBusConnection &bus)
{
    auto msg = QDBusMessage::createMethodCall(u"org.freedesktop.DBus"_s, u"/org/freedesktop/DBus"_s, u"org.freedesktop.DBus"_s, u"StartServiceByName"_s);
    msg.setArguments({Service, 0u});
    return bus.call(msg, QDBus::Block, 10'000).type() == QDBusMessage::ReplyMessage;
}
#endif

// Sends once the key is loaded and the relay is reachable (or it's clear it won't be).
void sendWhenReady(Daemon *daemon, const QStringList &files)
{
    const auto waiting = [daemon] {
        return daemon->state() == Daemon::State::Loading || daemon->state() == Daemon::State::Connecting;
    };
    if (!waiting())
        return daemon->sendFiles(files); // not set up, say
    auto *conn = new QMetaObject::Connection;
    *conn = QObject::connect(daemon, &Daemon::Changed, daemon, [daemon, files, conn, waiting](const QString &what) {
        if (what != u"status"_s || waiting())
            return;
        QObject::disconnect(*conn);
        delete conn;
        daemon->sendFiles(files);
    });
}

void printError(const QString &error)
{
    QTextStream(stderr) << "tidedropd: " << error << '\n';
}
}

int main(int argc, char **argv)
{
#ifdef Q_OS_WIN
    // A Windows GUI program has no console of its own; write --help and errors to the one it
    // was started from, if any.
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        std::freopen("CONOUT$", "w", stdout);
        std::freopen("CONOUT$", "w", stderr);
    }
#endif
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
#if TIDEDROP_KDE
    KLocalizedString::setApplicationDomain("tidedrop");
    KAboutData about(u"tidedropd"_s, i18n("TideDrop"), QStringLiteral(TIDEDROP_VERSION_STRING),
                     i18n("Shared clipboard and file sending between your devices"), KAboutLicense::GPL_V3);
    about.setDesktopFileName(u"org.kde.tidedrop"_s);
    KAboutData::setApplicationData(about);
    const QString description = about.shortDescription();
#else
    app.setApplicationName(u"tidedropd"_s);
    app.setApplicationVersion(QStringLiteral(TIDEDROP_VERSION_STRING));
    app.setWindowIcon(Icons::app());
    const QString description = i18n("Shared clipboard and file sending between your devices");
#endif

    QCommandLineParser parser;
    parser.setApplicationDescription(description);
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addOption({u"send"_s, i18n("Send the given files to your other devices (also the default when files are given).")});
    parser.addOption({u"join"_s, i18n("Set this device up with a link from Add Device."), u"link"_s});
#if TIDEDROP_KDE
    QCommandLineOption serviceOption(u"service"_s, i18n("Run the daemon in this process (how systemd and D-Bus start it)."));
    serviceOption.setFlags(QCommandLineOption::HiddenFromHelp);
    parser.addOption(serviceOption);
#endif
#ifdef Q_OS_WIN
    parser.addOption({u"uninstall"_s, i18n("Remove TideDrop from the Start menu, Send to and starting at sign-in.")});
#endif
    parser.addPositionalArgument(u"files"_s, i18n("Files to send."), u"[files…]"_s);
    parser.process(app);

    QStringList files;
    for (const QString &f : parser.positionalArguments())
        files << absolutePath(f);
    const QString joinLink = parser.value(u"join"_s);

#if TIDEDROP_KDE
    auto bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        printError(u"no D-Bus session bus"_s);
        return 1;
    }

    // Not running: unless this is the service, start it, so systemd watches over it and starts it
    // again if it dies. Without service files (a build run in place, no systemd) this one is it.
    if (!parser.isSet(serviceOption) && !bus.interface()->isServiceRegistered(Service))
        activate(bus);

    // Already running: hand the request over.
    if (bus.interface()->isServiceRegistered(Service)) {
        QDBusInterface iface(Service, Path, Service, bus);
        if (!files.isEmpty())
            iface.call(u"SendFiles"_s, files);
        if (!joinLink.isEmpty()) {
            iface.setTimeout(60'000);
            const QDBusReply<QString> r = iface.call(u"Join"_s, joinLink);
            const QString error = r.isValid() ? r.value() : r.error().message();
            if (!error.isEmpty()) {
                printError(error);
                return 1;
            }
        }
        return 0;
    }

    if (!Crypto::init()) {
        printError(u"libsodium failed to start"_s);
        return 1;
    }

    Daemon daemon;
    bus.registerObject(Path, &daemon, QDBusConnection::ExportScriptableSlots | QDBusConnection::ExportScriptableSignals);
    if (!bus.registerService(Service)) {
        printError(u"another one started at the same time"_s);
        return 0;
    }
    daemon.start();
#else
#ifdef Q_OS_WIN
    if (parser.isSet(u"uninstall"_s)) {
        WinShell::removeAll();
        QTextStream(stdout) << i18n("TideDrop is no longer in the Start menu or Send to, and won't start at sign-in. Its settings and keys "
                                    "are kept: to forget the keys too, choose Leave in its menu first.")
                            << '\n';
        return 0;
    }
#endif
    QJsonObject request;
    if (!files.isEmpty())
        request.insert(u"send"_s, QJsonArray::fromStringList(files));
    if (!joinLink.isEmpty())
        request.insert(u"join"_s, joinLink);
    if (request.isEmpty())
        request.insert(u"show"_s, true);

    std::unique_ptr<Daemon> daemonPtr;
    Instance instance;
    const bool first = instance.claim([&daemonPtr](const QJsonObject &r, const Instance::Reply &reply) {
        Daemon *daemon = daemonPtr.get();
        if (!daemon)
            return reply(u"Not started yet."_s);
        QStringList paths;
        for (const auto &v : r.value(u"send"_s).toArray())
            paths << v.toString();
        if (!paths.isEmpty())
            daemon->sendFiles(paths);
        if (r.contains(u"join"_s))
            return daemon->join(r.value(u"join"_s).toString(), reply);
        if (r.value(u"show"_s).toBool())
            daemon->tray()->activate();
        reply({});
    });

    // Already running: hand the request over.
    if (!first) {
        const auto error = Instance::forward(request, 60'000);
        if (!error) {
            printError(u"another tidedropd is running but doesn't answer"_s);
            return 1;
        }
        if (!error->isEmpty()) {
            printError(*error);
            return 1;
        }
        return 0;
    }

    if (!Crypto::init()) {
        printError(u"libsodium failed to start"_s);
        return 1;
    }

    daemonPtr = std::make_unique<Daemon>();
    Daemon &daemon = *daemonPtr;
#ifdef Q_OS_WIN
    WinShell::addShortcuts();
    WinShell::setStartAtLogin(daemon.config()->group(u"General"_s).readEntry("StartAtLogin", true));
#endif
    daemon.start();
    // Nothing else shows how to set it up here.
    if (daemon.state() == Daemon::State::Unconfigured && joinLink.isEmpty())
        daemon.tray()->showSetup();
#endif

    if (!joinLink.isEmpty()) {
        daemon.join(joinLink, [](const QString &error) {
            if (!error.isEmpty())
                printError(error);
        });
    }
    if (!files.isEmpty())
        sendWhenReady(&daemon, files);
    return app.exec();
}
