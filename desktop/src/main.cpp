// SPDX-License-Identifier: GPL-3.0-or-later
// tidedropd: the TideDrop daemon. Run without arguments it stays in the background; with
// --send it hands files to the running daemon (starting one if needed); --join sets it up.
#include "crypto.h"
#include "daemon.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusInterface>
#include <QDir>
#include <QDBusReply>
#include <QFileInfo>
#include <QTextStream>
#include <QTimer>
#include <QUrl>

#include <KAboutData>
#include <KLocalizedString>

using namespace Qt::Literals::StringLiterals;

static const auto Service = u"org.kde.tidedrop"_s;
static const auto Path = u"/TideDrop"_s;

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    KLocalizedString::setApplicationDomain("tidedrop");
    KAboutData about(u"tidedropd"_s, i18n("TideDrop"), u"0.1.0"_s, i18n("Shared clipboard and file sending between your devices"),
                     KAboutLicense::GPL_V3);
    about.setDesktopFileName(u"org.kde.tidedrop"_s);
    KAboutData::setApplicationData(about);

    QCommandLineParser parser;
    parser.setApplicationDescription(about.shortDescription());
    parser.addHelpOption();
    parser.addOption({u"send"_s, i18n("Send the given files to your other devices.")});
    parser.addOption({u"join"_s, i18n("Set this device up with a link from Add Device."), u"link"_s});
    parser.addPositionalArgument(u"files"_s, i18n("Files to send (with --send)."), u"[files…]"_s);
    parser.process(app);

    QStringList files;
    for (const QString &f : parser.positionalArguments())
        files << QFileInfo(QUrl::fromUserInput(f, QDir::currentPath()).toLocalFile()).absoluteFilePath();

    auto bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        QTextStream(stderr) << "tidedropd: no D-Bus session bus\n";
        return 1;
    }

    // Already running: hand the request over.
    if (bus.interface()->isServiceRegistered(Service)) {
        QDBusInterface iface(Service, Path, Service, bus);
        if (parser.isSet(u"send"_s) && !files.isEmpty())
            iface.call(u"SendFiles"_s, files);
        if (parser.isSet(u"join"_s)) {
            iface.setTimeout(60'000);
            const QDBusReply<QString> r = iface.call(u"Join"_s, parser.value(u"join"_s));
            const QString error = r.isValid() ? r.value() : r.error().message();
            if (!error.isEmpty()) {
                QTextStream(stderr) << "tidedropd: " << error << '\n';
                return 1;
            }
        }
        return 0;
    }

    if (!Crypto::init()) {
        QTextStream(stderr) << "tidedropd: libsodium failed to start\n";
        return 1;
    }

    Daemon daemon;
    bus.registerObject(Path, &daemon, QDBusConnection::ExportScriptableSlots | QDBusConnection::ExportScriptableSignals);
    if (!bus.registerService(Service)) {
        QTextStream(stderr) << "tidedropd: another one started at the same time\n";
        return 0;
    }
    daemon.start();

    if (parser.isSet(u"join"_s)) {
        daemon.join(parser.value(u"join"_s), [](const QString &error) {
            if (!error.isEmpty())
                QTextStream(stderr) << "tidedropd: " << error << '\n';
        });
    }
    if (parser.isSet(u"send"_s) && !files.isEmpty()) {
        // Once the key is loaded and the relay is reachable.
        auto *pending = new QStringList(files);
        auto *conn = new QMetaObject::Connection;
        *conn = QObject::connect(&daemon, &Daemon::Changed, &daemon, [&daemon, pending, conn](const QString &what) {
            if (what != u"status"_s || daemon.state() == Daemon::State::Loading || daemon.state() == Daemon::State::Connecting)
                return;
            QObject::disconnect(*conn);
            daemon.sendFiles(*pending);
            delete pending;
            delete conn;
        });
    }
    return app.exec();
}
