// SPDX-License-Identifier: GPL-3.0-or-later
#include "daemon.h"

#include "clipboard.h"
#include "filenames.h"
#include "l10n.h"
#include "secrets.h"
#include "transfers.h"
#include "version.h"
#include "tray.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMimeData>
#include <QMimeDatabase>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QStandardPaths>
#include <QSysInfo>
#include <QUrl>

#if TIDEDROP_KDE
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusServiceWatcher>
#include <QDesktopServices>

#include <KNotification>
#endif

#ifdef Q_OS_WIN
#include "winshell.h"
#endif

using namespace Qt::Literals::StringLiterals;

namespace
{
const auto WalletGroupKey = u"group-key"_s;
const auto WalletDeviceKey = u"device-private-key"_s;
const auto OwnMime = u"application/x-tidedrop-id"_s;
#if TIDEDROP_KDE
const auto BarService = u"org.kde.liquidshell.TideDropBar"_s;
#endif
constexpr int RecentMax = 50;

QByteArray hashOf(const QByteArray &data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256);
}

#if TIDEDROP_KDE
QString json(const QJsonValue &v)
{
    return QString::fromUtf8(v.isArray() ? QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact)
                                         : QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
}
#endif
}

Daemon::Daemon(QObject *parent)
    : QObject(parent)
    , m_config(openConfig(u"tidedroprc"_s))
    , m_nam(new QNetworkAccessManager(this))
    , m_relay(new Relay(m_nam, this))
#if TIDEDROP_KDE
    , m_barWatcher(new QDBusServiceWatcher(BarService, QDBusConnection::sessionBus(),
                                           QDBusServiceWatcher::WatchForRegistration | QDBusServiceWatcher::WatchForUnregistration, this))
    , m_phoneJoinClient(new QDBusServiceWatcher({}, QDBusConnection::sessionBus(), QDBusServiceWatcher::WatchForUnregistration, this))
#endif
{
    m_nam->setAutoDeleteReplies(false);

    connect(m_relay, &Relay::onlineChanged, this, [this] {
        if (!configured())
            return;
        if (m_relay->online()) {
            setState(State::Online);
            refreshDevices();
            fetchWaiting();
            if (!m_pendingText.isEmpty())
                sendText(std::exchange(m_pendingText, {}));
        } else {
            setState(State::Offline);
        }
    });
    connect(m_relay, &Relay::itemArrived, this, &Daemon::onItem);
    connect(m_relay, &Relay::itemDeleted, this, [this](const QString &id) {
        m_handled.remove(id);
    });
    connect(m_relay, &Relay::devicesChanged, this, &Daemon::refreshDevices);
    connect(m_relay, &Relay::rotated, this, &Daemon::onRotated);
    connect(m_relay, &Relay::removed, this, &Daemon::onRemoved);
    connect(m_relay, &Relay::connectError, this, [this](const QString &msg) {
        m_error = msg;
        Q_EMIT Changed(u"status"_s);
    });

    m_clipDebounce.setSingleShot(true);
    m_clipDebounce.setInterval(200);
    connect(&m_clipDebounce, &QTimer::timeout, this, &Daemon::onClipboardChanged);
    connect(Clipboard::system(), &SystemClipboard::changed, this, [this](QClipboard::Mode mode) {
        if (mode == QClipboard::Clipboard)
            m_clipDebounce.start();
    });

    m_transferThrottle.setSingleShot(true);
    m_transferThrottle.setInterval(250);
    connect(&m_transferThrottle, &QTimer::timeout, this, [this] {
        Q_EMIT Changed(u"transfers"_s);
    });

#if TIDEDROP_KDE
    connect(m_barWatcher, &QDBusServiceWatcher::serviceRegistered, this, [this] {
        m_tray->update();
    });
    connect(m_barWatcher, &QDBusServiceWatcher::serviceUnregistered, this, [this] {
        m_tray->update();
    });
#endif

    m_phoneJoin.poll.setSingleShot(true);
    m_phoneJoin.poll.setInterval(2000);
    connect(&m_phoneJoin.poll, &QTimer::timeout, this, &Daemon::pollPhoneJoin);
#if TIDEDROP_KDE
    connect(m_phoneJoinClient, &QDBusServiceWatcher::serviceUnregistered, this, [this] {
        m_phoneJoinClient->setWatchedServices({});
        cancelPhoneJoin();
    });
#endif

    m_tray = new Tray(this);
}

Daemon::~Daemon() = default;

void Daemon::notify(const QString &event, const QString &title, const QString &text, const QString &path)
{
#if TIDEDROP_KDE
    auto *n = new KNotification(event, KNotification::CloseOnTimeout);
    n->setComponentName(u"tidedropd"_s);
    n->setTitle(title);
    n->setText(text);
    n->setIconName(u"tidedrop"_s);
    if (!path.isEmpty()) {
        const QUrl url = QUrl::fromLocalFile(path);
        auto *open = n->addAction(i18n("Open"));
        QObject::connect(open, &KNotificationAction::activated, [url] {
            QDesktopServices::openUrl(url);
        });
        auto *show = n->addAction(i18n("Show in Folder"));
        QObject::connect(show, &KNotificationAction::activated, [url] {
            QDesktopServices::openUrl(url.adjusted(QUrl::RemoveFilename));
        });
    }
    n->sendEvent();
#else
    Q_UNUSED(event);
    m_tray->showMessage(title, text, path);
#endif
}

void Daemon::start()
{
    const ConfigGroup g = m_config->group(u"General"_s);
    m_deviceId = g.readEntry("DeviceId");
    m_server = QUrl(g.readEntry("Server"));
    m_keys.publicKey = g.readEntry("PublicKey");
    if (m_deviceId.isEmpty() || m_server.isEmpty() || m_keys.publicKey.isEmpty())
        return setState(State::Unconfigured);
    loadSecrets();
}

bool Daemon::barPresent() const
{
#if TIDEDROP_KDE
    return QDBusConnection::sessionBus().interface()->isServiceRegistered(BarService);
#else
    return false;
#endif
}

// ---------------------------------------------------------------- state

void Daemon::setState(State s, const QString &error)
{
    m_state = s;
    if (s != State::Offline)
        m_error = error;
    Q_EMIT Changed(u"status"_s);
    m_tray->update();
}

bool Daemon::paused() const
{
    return m_config->group(u"General"_s).readEntry("Paused", false);
}

QString Daemon::deviceName() const
{
    const QString fallback = QSysInfo::machineHostName();
    return m_config->group(u"General"_s).readEntry("DeviceName", fallback);
}

QString Daemon::statusText() const
{
    switch (m_state) {
    case State::Loading:
        return i18n("Starting…");
    case State::Unconfigured:
        return i18n("Not set up");
    case State::Connecting:
        return i18n("Connecting…");
    case State::Online:
        return paused() ? i18n("Paused") : i18n("Connected");
    case State::Offline:
        return m_error.isEmpty() ? i18n("Offline, retrying…") : i18n("Offline: %1", m_error);
    case State::Error:
        return m_error;
    }
    return {};
}

// ---------------------------------------------------------------- secrets

void Daemon::loadSecrets()
{
    setState(State::Loading);
    Secrets::read(this, WalletGroupKey, [this](const QString &groupKey, const QString &error) {
        if (error == u"notfound"_s)
            return setState(State::Unconfigured);
        if (!error.isEmpty())
            return setState(State::Error, i18n("Can't read TideDrop's key from the wallet: %1", error));
        const QByteArray K = Crypto::unb64(groupKey);
        Secrets::read(this, WalletDeviceKey, [this, K](const QString &privateKey, const QString &error) {
            if (!error.isEmpty() || K.size() != 32)
                return setState(State::Error, i18n("Can't read TideDrop's key from the wallet: %1", error));
            m_keys.privateKey = privateKey;
            applyKey(K);
            setState(State::Connecting);
            m_relay->connectPush();
        });
    });
}

void Daemon::saveSecrets(const QByteArray &K, Done done)
{
    Secrets::write(this, WalletGroupKey, Crypto::b64(K), [this, done](const QString &error) {
        if (!error.isEmpty())
            return done(i18n("Can't save the key in the wallet: %1", error));
        Secrets::write(this, WalletDeviceKey, m_keys.privateKey, [done](const QString &error) {
            done(error.isEmpty() ? QString() : i18n("Can't save the key in the wallet: %1", error));
        });
    });
}

void Daemon::applyKey(const QByteArray &K)
{
    m_K = K;
    m_group = Crypto::derive(K);
    m_relay->setCredentials(m_server, m_group, m_deviceId);
}

void Daemon::wipe()
{
    m_relay->clearCredentials();
    for (auto *t : std::as_const(m_transfers))
        t->cancel();
    for (const auto &key : {WalletGroupKey, WalletDeviceKey})
        Secrets::remove(this, key);
    ConfigGroup g = m_config->group(u"General"_s);
    if (!m_server.isEmpty())
        g.writeEntry("LastServer", m_server.toString());
    for (const char *key : {"DeviceId", "Server", "PublicKey"})
        g.deleteEntry(key);
    m_config->sync();
    m_K.clear();
    m_group = {};
    m_keys = {};
    m_deviceId.clear();
    m_server.clear();
    m_devices.clear();
    m_handled.clear();
    Q_EMIT Changed(u"devices"_s);
    setState(State::Unconfigured);
}

// ---------------------------------------------------------------- setup

void Daemon::registerDevice(Done done)
{
    const QJsonObject body{{u"deviceId"_s, m_deviceId},
                           {u"publicKey"_s, m_keys.publicKey},
                           {u"name"_s, Crypto::sealName(m_group.nameKey, m_deviceId, deviceName())}};
    m_relay->sendJson("POST", u"/api/devices"_s, body, [done](const Relay::Reply &r) {
        done(r.ok() ? QString() : r.error);
    });
}

static std::optional<QUrl> parseServer(const QString &text)
{
    QString t = text.trimmed();
    if (!t.contains(u"://"_s))
        t.prepend(u"https://"_s);
    QUrl url(t);
    if (!url.isValid() || url.host().isEmpty() || (url.scheme() != u"https"_s && url.scheme() != u"http"_s))
        return std::nullopt;
    QUrl origin;
    origin.setScheme(url.scheme());
    origin.setHost(url.host());
    origin.setPort(url.port());
    return origin;
}

void Daemon::create(const QString &serverText, const QString &registrationToken, Done done)
{
    if (configured())
        return done(i18n("This device is already set up. Leave first."));
    const auto server = parseServer(serverText);
    if (!server)
        return done(i18n("That isn't a server address."));
    const QByteArray K = Crypto::randomBytes(32);
    const auto group = Crypto::derive(K);
    Relay::createGroup(m_nam, *server, registrationToken, group, this, [this, server = *server, K, done](const Relay::Reply &r) {
        if (!r.ok())
            return done(r.status == 403 ? i18n("The server didn't accept the registration token.") : r.error);
        m_server = server;
        m_deviceId = Crypto::randomId();
        m_keys = Crypto::newKeyPair();
        applyKey(K);
        registerDevice([this, K, done](const QString &error) {
            if (!error.isEmpty()) {
                wipe();
                return done(error);
            }
            saveSecrets(K, [this, done](const QString &error) {
                if (!error.isEmpty()) {
                    wipe();
                    return done(error);
                }
                ConfigGroup g = m_config->group(u"General"_s);
                g.writeEntry("Server", m_server.toString());
                g.writeEntry("DeviceId", m_deviceId);
                g.writeEntry("PublicKey", m_keys.publicKey);
                m_config->sync();
                setState(State::Connecting);
                m_relay->connectPush();
                done({});
            });
        });
    });
}

void Daemon::join(const QString &link, Done done)
{
    if (configured())
        return done(i18n("This device is already set up. Leave first."));
    const auto parsed = Crypto::parsePairingLink(link);
    if (!parsed)
        return done(i18n("That isn't a TideDrop link. Use Add Device on one of your other devices to get one."));
    joinWithKey(QUrl(parsed->origin), parsed->K, done);
}

void Daemon::joinWithKey(const QUrl &server, const QByteArray &K, Done done)
{
    if (configured())
        return done(i18n("This device is already set up. Leave first."));
    m_server = server;
    m_deviceId = Crypto::randomId();
    m_keys = Crypto::newKeyPair();
    applyKey(K);
    registerDevice([this, K, done](const QString &error) {
        if (!error.isEmpty()) {
            m_K.clear();
            m_relay->clearCredentials();
            m_server.clear();
            m_deviceId.clear();
            m_keys = {};
            return done(error);
        }
        saveSecrets(K, [this, done](const QString &error) {
            if (!error.isEmpty()) {
                wipe();
                return done(error);
            }
            ConfigGroup g = m_config->group(u"General"_s);
            g.writeEntry("Server", m_server.toString());
            g.writeEntry("DeviceId", m_deviceId);
            g.writeEntry("PublicKey", m_keys.publicKey);
            m_config->sync();
            setState(State::Connecting);
            m_relay->connectPush();
            done({});
        });
    });
}

// ---------------------------------------------------------------- pairing with a phone

namespace
{
constexpr int PhoneJoinMinutes = 10;
}

QString Daemon::lastServer() const
{
    const ConfigGroup g = m_config->group(u"General"_s);
    for (const QString &s : {g.readEntry("Server"), g.readEntry("LastServer"), QStringLiteral(TIDEDROP_DEFAULT_SERVER)})
        if (!s.isEmpty())
            return s;
    return {};
}

void Daemon::setPhoneJoin(PhoneJoin state, const QString &error)
{
    m_phoneJoin.state = state;
    m_phoneJoin.error = error;
    if (state != PhoneJoin::Waiting) {
        m_phoneJoin.poll.stop();
        if (auto *r = std::exchange(m_phoneJoin.reply, nullptr))
            r->abort();
    }
    if (state == PhoneJoin::Idle || state == PhoneJoin::Failed) {
        // Nothing of an unfinished pairing stays behind.
        m_phoneJoin.K.fill('\0');
        m_phoneJoin.K.clear();
        m_phoneJoin.pin.clear();
        m_phoneJoin.keys = {};
        m_phoneJoin.link.clear();
    }
    Q_EMIT Changed(u"phonejoin"_s);
}

QString Daemon::startPhoneJoin(const QString &serverText, QString *error)
{
    if (configured()) {
        *error = i18n("This device is already set up. Leave first.");
        return {};
    }
    const QString text = serverText.trimmed().isEmpty() ? lastServer() : serverText;
    const auto server = parseServer(text);
    if (!server) {
        *error = text.trimmed().isEmpty() ? i18n("Type the address of your TideDrop server.") : i18n("That isn't a server address.");
        return {};
    }
    cancelPhoneJoin();
#if TIDEDROP_KDE
    m_phoneJoinClient->setWatchedServices(calledFromDBus() ? QStringList{message().service()} : QStringList{});
#endif
    if (server->toString() != lastServer()) {
        ConfigGroup g = m_config->group(u"General"_s);
        g.writeEntry("LastServer", server->toString());
        m_config->sync();
    }
    m_phoneJoin.server = *server;
    newPhoneJoinCode();
    return m_phoneJoin.link;
}

void Daemon::newPhoneJoinCode()
{
    if (auto *r = std::exchange(m_phoneJoin.reply, nullptr))
        r->abort();
    m_phoneJoin.keys = Crypto::newKeyPair();
    m_phoneJoin.expires = QDateTime::currentDateTimeUtc().addSecs(PhoneJoinMinutes * 60);
    m_phoneJoin.link = Crypto::joinLink(m_phoneJoin.server.toString(), m_phoneJoin.keys.publicKey);
    setPhoneJoin(PhoneJoin::Waiting);
    pollPhoneJoin();
}

void Daemon::pollPhoneJoin()
{
    if (m_phoneJoin.state != PhoneJoin::Waiting || m_phoneJoin.reply)
        return;
    if (QDateTime::currentDateTimeUtc() > m_phoneJoin.expires)
        return newPhoneJoinCode(); // the server wouldn't keep an answer for this one much longer
    const QString publicKey = m_phoneJoin.keys.publicKey;
    m_phoneJoin.reply = Relay::getJoinAnswer(m_nam, m_phoneJoin.server, publicKey, this, [this, publicKey](const Relay::Reply &r) {
        if (m_phoneJoin.keys.publicKey != publicKey)
            return; // cancelled, or a new code since
        m_phoneJoin.reply = nullptr;
        if (m_phoneJoin.state != PhoneJoin::Waiting)
            return;
        if (r.status == 404 || r.status == 0 || r.status >= 500) {
            // Not answered yet, or the server can't be reached for a moment: keep asking.
            m_phoneJoin.poll.start();
            return;
        }
        if (!r.ok())
            return setPhoneJoin(PhoneJoin::Failed, r.error);
        const auto answer = Crypto::openJoinAnswer(r.json.toObject().value(u"sealed"_s).toString(), m_phoneJoin.keys);
        if (!answer)
            return setPhoneJoin(PhoneJoin::Failed, i18n("The answer to this code couldn't be read. Try again with a new code."));
        m_phoneJoin.K = answer->K;
        m_phoneJoin.pin = answer->pin;
        setPhoneJoin(PhoneJoin::NeedPin);
    });
}

void Daemon::acceptPhoneJoin(Done done)
{
    if (m_phoneJoin.state != PhoneJoin::NeedPin)
        return done(i18n("No phone has answered this code yet."));
    const QUrl server = m_phoneJoin.server;
    const QByteArray K = m_phoneJoin.K;
    setPhoneJoin(PhoneJoin::Idle);
    joinWithKey(server, K, done);
}

void Daemon::cancelPhoneJoin()
{
    if (m_phoneJoin.state != PhoneJoin::Idle)
        setPhoneJoin(PhoneJoin::Idle);
}

void Daemon::leave(Done done)
{
    if (!configured())
        return done({});
    m_relay->sendJson("DELETE", u"/api/devices/%1"_s.arg(m_deviceId), {}, [this, done](const Relay::Reply &r) {
        // Forget the key even when the server can't be reached: leaving must always work here.
        wipe();
        done(r.ok() || r.status == 403 || r.status == 410 ? QString() : i18n("Left, but the server wasn't told: %1", r.error));
    });
}

void Daemon::removeDevice(const QString &id, Done done)
{
    if (!configured())
        return done(i18n("Not set up."));
    if (id == m_deviceId)
        return done(i18n("Use Leave to remove this device."));
    // Fresh list, so the rotation covers exactly the devices the server has.
    m_relay->getJson(u"/api/devices"_s, [this, id, done](const Relay::Reply &r) {
        if (!r.ok())
            return done(r.error);
        const QByteArray K2 = Crypto::randomBytes(32);
        const auto g2 = Crypto::derive(K2);
        QJsonObject devices;
        bool found = false;
        for (const auto &v : r.json.toArray()) {
            const QJsonObject d = v.toObject();
            const QString did = d.value(u"deviceId"_s).toString();
            if (did == id) {
                found = true;
                continue;
            }
            const QString name = Crypto::openName(m_group.nameKey, did, d.value(u"name"_s).toString()).value_or(i18n("Unknown device"));
            devices.insert(did,
                           QJsonObject{{u"sealedKey"_s, Crypto::sealKeyFor(K2, d.value(u"publicKey"_s).toString())},
                                       {u"name"_s, Crypto::sealName(g2.nameKey, did, name)}});
        }
        if (!found)
            return done(i18n("That device isn't in the group any more."));
        const QJsonObject body{{u"groupId"_s, g2.groupId}, {u"token"_s, g2.token}, {u"remove"_s, QJsonArray{id}}, {u"devices"_s, devices}};
        // Save the new key first: if the rotation then fails, the old one is restored.
        const QByteArray oldK = m_K;
        saveSecrets(K2, [this, body, K2, oldK, done](const QString &error) {
            if (!error.isEmpty())
                return done(error);
            m_relay->sendJson("POST", u"/api/rotate"_s, body, [this, K2, oldK, done](const Relay::Reply &r) {
                if (!r.ok()) {
                    saveSecrets(oldK, [](const QString &) { });
                    return done(r.error);
                }
                m_relay->disconnectPush();
                applyKey(K2);
                setState(State::Connecting);
                m_relay->connectPush();
                done({});
            });
        });
    });
}

QString Daemon::pairingLink() const
{
    return configured() ? Crypto::pairingLink(m_server.toString(), m_K) : QString();
}

// ---------------------------------------------------------------- rotation and removal

void Daemon::onRotated()
{
    m_relay->getJson(u"/api/rotation"_s, [this](const Relay::Reply &r) {
        if (r.status == 403 || r.status == 404)
            return onRemoved();
        if (r.status == 409) { // the key didn't change after all
            setState(State::Connecting);
            m_relay->connectPush();
            return;
        }
        if (!r.ok()) {
            setState(State::Offline, r.error);
            QTimer::singleShot(10'000, this, &Daemon::onRotated);
            return;
        }
        const QByteArray K2 = Crypto::openSealedKey(r.json.toObject().value(u"sealedKey"_s).toString(), m_keys);
        if (K2.size() != 32)
            return setState(State::Error, i18n("Got a new group key that this device can't open."));
        saveSecrets(K2, [this, K2](const QString &error) {
            if (!error.isEmpty())
                return setState(State::Error, error);
            applyKey(K2);
            setState(State::Connecting);
            m_relay->connectPush();
        });
    });
}

void Daemon::onRemoved()
{
    wipe();
    notify(u"removed"_s, i18n("TideDrop"), i18n("This device was removed from your TideDrop devices."));
}

// ---------------------------------------------------------------- devices

void Daemon::refreshDevices()
{
    m_relay->getJson(u"/api/devices"_s, [this](const Relay::Reply &r) {
        if (!r.ok())
            return;
        QList<Device> list;
        for (const auto &v : r.json.toArray()) {
            const QJsonObject o = v.toObject();
            Device d;
            d.id = o.value(u"deviceId"_s).toString();
            d.name = Crypto::openName(m_group.nameKey, d.id, o.value(u"name"_s).toString()).value_or(i18n("Unknown device"));
            d.publicKey = o.value(u"publicKey"_s).toString();
            d.online = o.value(u"online"_s).toBool();
            d.lastSeen = qint64(o.value(u"lastSeen"_s).toDouble());
            list << d;
        }
        std::sort(list.begin(), list.end(), [this](const Device &a, const Device &b) {
            if ((a.id == m_deviceId) != (b.id == m_deviceId))
                return a.id == m_deviceId;
            return a.name.localeAwareCompare(b.name) < 0;
        });
        m_devices = list;
        Q_EMIT Changed(u"devices"_s);
        m_tray->update();
    });
}

QString Daemon::nameOf(const QString &deviceId) const
{
    for (const auto &d : m_devices)
        if (d.id == deviceId)
            return d.name;
    return i18n("another device");
}

// ---------------------------------------------------------------- receiving

void Daemon::fetchWaiting()
{
    m_relay->getJson(u"/api/items"_s, [this](const Relay::Reply &r) {
        if (!r.ok())
            return;
        for (const auto &v : r.json.toArray())
            onItem(v.toObject());
    });
}

void Daemon::onItem(const QJsonObject &item)
{
    const QString id = item.value(u"id"_s).toString();
    if (id.isEmpty() || m_handled.contains(id))
        return;
    m_handled.insert(id);
    const auto meta = Crypto::openMeta(m_group, id, item.value(u"from"_s).toString(), item.value(u"meta"_s).toString());
    if (!meta) {
        qWarning() << "tidedropd: an item didn't decrypt; dropping it";
        return finishItem(id);
    }
    const QString type = meta->value(u"type"_s).toString();
    if (type == u"text"_s)
        receiveText(item, *meta);
    else if (type == u"image"_s || type == u"file"_s)
        receiveBlob(item, *meta);
    else
        finishItem(id);
}

void Daemon::finishItem(const QString &id)
{
    m_relay->ack(id);
}

void Daemon::receiveText(const QJsonObject &item, const QJsonObject &meta)
{
    const QString id = item.value(u"id"_s).toString();
    const QString text = meta.value(u"text"_s).toString();
    const ConfigGroup g = m_config->group(u"General"_s);
    if (!paused() && g.readEntry("SyncText", true))
        putOnClipboard(id, text, {});
    addRecent({id, u"text"_s, text, {}, {}, nameOf(item.value(u"from"_s).toString()), QDateTime::currentDateTime()});
    finishItem(id);
}

void Daemon::receiveBlob(const QJsonObject &item, const QJsonObject &meta)
{
    const QString id = item.value(u"id"_s).toString();
    const bool isFile = item.value(u"kind"_s).toString() == u"file"_s || meta.value(u"type"_s).toString() == u"file"_s;
    const qint64 size = qint64(meta.value(u"size"_s).toDouble());
    const ConfigGroup g = m_config->group(u"General"_s);
    if (!isFile && (paused() || !g.readEntry("SyncImages", true) || size > g.readEntry("MaxImageMB", 25) * 1024 * 1024)) {
        return finishItem(id);
    }
    const QString path = isFile ? uniqueDownloadPath(meta.value(u"name"_s).toString()) : QString();
    auto *dl = new Download(m_relay, item, meta, path, this);
    if (dl->name.isEmpty())
        dl->name = isFile ? QFileInfo(path).fileName() : i18n("Image");
    const QString from = nameOf(item.value(u"from"_s).toString());
    connect(dl, &Transfer::finished, this, [this, dl, id, isFile, from](const QString &error) {
        if (error.isEmpty() || dl->permanentFailure)
            finishItem(id);
        else
            m_handled.remove(id); // try again when it's offered again
        if (!error.isEmpty()) {
            if (isFile)
                notify(u"error"_s, i18n("Couldn't receive %1", dl->name), error);
            return;
        }
        if (isFile) {
            addRecent({id, u"file"_s, {}, {}, dl->path, from, QDateTime::currentDateTime()});
            notify(u"fileReceived"_s, i18n("Received from %1", from), QFileInfo(dl->path).fileName(), dl->path);
        } else {
            putOnClipboard(id, {}, dl->data);
            addRecent({id, u"image"_s, {}, dl->data, {}, from, QDateTime::currentDateTime()});
        }
    });
    addTransfer(dl);
    dl->start();
}

QString Daemon::uniqueDownloadPath(const QString &rawName) const
{
    QString dirPath = m_config->group(u"General"_s).readEntry("DownloadDir", QString());
    if (dirPath.isEmpty())
        dirPath = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    QDir().mkpath(dirPath);
    const QDir dir(dirPath);
    QString name = FileNames::safe(rawName, FileNames::WindowsRules);
    if (name.isEmpty())
        name = i18n("Received file");
    const QFileInfo fi(name);
    const QString base = fi.completeBaseName(), suffix = fi.suffix().isEmpty() ? QString() : u"."_s + fi.suffix();
    QString candidate = dir.filePath(name);
    for (int i = 2; QFileInfo::exists(candidate); ++i)
        candidate = dir.filePath(u"%1 (%2)%3"_s.arg(base).arg(i).arg(suffix));
    return candidate;
}

void Daemon::putOnClipboard(const QString &itemId, const QString &text, const QByteArray &png)
{
    auto *mime = new QMimeData;
    if (!png.isEmpty()) {
        mime->setData(u"image/png"_s, png);
        m_lastClip = hashOf(png);
    } else {
        mime->setText(text);
        m_lastClip = hashOf(text.toUtf8());
    }
    mime->setData(OwnMime, itemId.toLatin1());
    Clipboard::system()->setMimeData(mime, QClipboard::Clipboard);
}

// ---------------------------------------------------------------- sending

void Daemon::onClipboardChanged()
{
    if (!configured() || paused())
        return;
    const QMimeData *mime = Clipboard::system()->mimeData(QClipboard::Clipboard);
    if (!mime || mime->hasFormat(OwnMime))
        return;
    // Password managers mark what they copy; it never leaves this computer.
    if (Clipboard::isSecret(mime))
        return;
    // Copied files are sent on purpose (Send to TideDrop), not as a list of local paths.
    if (mime->hasUrls()) {
        const auto urls = mime->urls();
        if (std::all_of(urls.begin(), urls.end(), [](const QUrl &u) {
                return u.isLocalFile();
            }))
            return;
    }
    const ConfigGroup g = m_config->group(u"General"_s);
    if (mime->hasImage() && g.readEntry("SyncImages", true)) {
        QByteArray png = mime->data(u"image/png"_s);
        if (png.isEmpty()) {
            const QImage img = qvariant_cast<QImage>(mime->imageData());
            if (img.isNull())
                return;
            QBuffer buf(&png);
            buf.open(QIODevice::WriteOnly);
            img.save(&buf, "PNG");
        }
        if (png.size() > g.readEntry("MaxImageMB", 25) * 1024 * 1024)
            return;
        const QByteArray h = hashOf(png);
        if (h == m_lastClip)
            return;
        m_lastClip = h;
        return sendImage(png);
    }
    if (mime->hasText() && g.readEntry("SyncText", true)) {
        const QString text = mime->text();
        const QByteArray utf8 = text.toUtf8();
        if (text.isEmpty() || utf8.size() > Crypto::MaxText)
            return;
        const QByteArray h = hashOf(utf8);
        if (h == m_lastClip)
            return;
        m_lastClip = h;
        sendText(text);
    }
}

void Daemon::sendText(const QString &text)
{
    if (!configured())
        return;
    if (!m_relay->online()) {
        m_pendingText = text; // only the latest copy matters
        return;
    }
    const QString id = Crypto::randomId();
    const QJsonObject meta{{u"type"_s, u"text"_s}, {u"text"_s, text}, {u"created"_s, double(QDateTime::currentMSecsSinceEpoch())}};
    const QJsonObject item{{u"id"_s, id},
                           {u"kind"_s, u"clip"_s},
                           {u"meta"_s, Crypto::sealMeta(m_group, id, m_deviceId, meta)},
                           {u"chunks"_s, 0},
                           {u"size"_s, 0}};
    m_relay->sendJson("POST", u"/api/items"_s, item, [this, text](const Relay::Reply &r) {
        if (!r.ok()) {
            qWarning() << "tidedropd: sending text failed:" << r.error;
            if (r.status == 0)
                m_pendingText = text;
        }
    });
    addRecent({id, u"text"_s, text, {}, {}, {}, QDateTime::currentDateTime()});
}

void Daemon::sendImage(const QByteArray &png)
{
    if (!configured() || !m_relay->online())
        return;
    auto *buf = new QBuffer;
    buf->setData(png);
    buf->open(QIODevice::ReadOnly);
    auto *up = new Upload(m_relay, m_group, m_deviceId, u"clip"_s,
                          QJsonObject{{u"type"_s, u"image"_s}, {u"mime"_s, u"image/png"_s}, {u"name"_s, i18n("Image.png")}}, buf, this);
    addRecent({up->id, u"image"_s, {}, png, {}, {}, QDateTime::currentDateTime()});
    addTransfer(up);
    up->start();
}

void Daemon::sendFiles(const QStringList &paths)
{
    if (!configured()) {
#if TIDEDROP_KDE
        notify(u"error"_s, i18n("TideDrop isn't set up"), i18n("Set it up in Liquid Settings, or from the TideDrop icon."));
#else
        notify(u"error"_s, i18n("TideDrop isn't set up"), i18n("Set it up from the TideDrop icon in the notification area."));
#endif
        return;
    }
    const qint64 max = m_config->group(u"General"_s).readEntry("MaxFileMB", 2048) * 1024LL * 1024LL;
    for (const QString &p : paths) {
        const QString path = QUrl(p).isLocalFile() ? QUrl(p).toLocalFile() : p;
        const QFileInfo fi(path);
        if (fi.isDir()) {
            notify(u"error"_s, i18n("Can't send %1", fi.fileName()), i18n("Folders can't be sent; compress it first."));
            continue;
        }
        auto *file = new QFile(path);
        if (!file->open(QIODevice::ReadOnly)) {
            notify(u"error"_s, i18n("Can't send %1", fi.fileName()), file->errorString());
            delete file;
            continue;
        }
        if (file->size() > max) {
            notify(u"error"_s, i18n("Can't send %1", fi.fileName()), i18n("It's larger than %1 MB.", max / 1024 / 1024));
            delete file;
            continue;
        }
        const QString mimeType = QMimeDatabase().mimeTypeForFile(fi).name();
        auto *up = new Upload(m_relay, m_group, m_deviceId, u"file"_s,
                              QJsonObject{{u"type"_s, u"file"_s}, {u"mime"_s, mimeType}, {u"name"_s, fi.fileName()}}, file, this);
        connect(up, &Transfer::finished, this, [this, up](const QString &error) {
            if (!error.isEmpty() && error != i18n("Cancelled"))
                notify(u"error"_s, i18n("Couldn't send %1", up->name), error);
            else if (error.isEmpty() && up->recipients == 0)
                notify(u"error"_s, i18n("Nothing sent"), i18n("There are no other devices to send %1 to. Add one first.", up->name));
            else if (error.isEmpty())
                notify(u"fileSent"_s, i18n("Sent %1", up->name),
                           i18np("It's on its way to your other device.", "It's on its way to your %1 other devices.", up->recipients));
        });
        addTransfer(up);
        up->start();
    }
}

void Daemon::addTransfer(Transfer *t)
{
    m_transfers << t;
    connect(t, &Transfer::progress, this, &Daemon::emitTransfersThrottled);
    connect(t, &Transfer::finished, this, [this, t] {
        m_transfers.removeOne(t);
        t->deleteLater();
        Q_EMIT Changed(u"transfers"_s);
    });
    Q_EMIT Changed(u"transfers"_s);
}

void Daemon::emitTransfersThrottled()
{
    if (!m_transferThrottle.isActive())
        m_transferThrottle.start();
}

void Daemon::addRecent(Recent r)
{
    m_recent.prepend(std::move(r));
    const int max = std::clamp(m_config->group(u"General"_s).readEntry("RecentCount", 20), 0, RecentMax);
    while (m_recent.size() > max)
        m_recent.removeLast();
    Q_EMIT Changed(u"recent"_s);
    m_tray->update();
}

void Daemon::copyRecent(const QString &id)
{
    for (const auto &r : std::as_const(m_recent)) {
        if (r.id != id)
            continue;
        if (r.type == u"file"_s) {
            auto *mime = new QMimeData;
            mime->setUrls({QUrl::fromLocalFile(r.name)});
            mime->setData(OwnMime, id.toLatin1());
            Clipboard::system()->setMimeData(mime, QClipboard::Clipboard);
        } else {
            putOnClipboard(id, r.text, r.image);
        }
        return;
    }
}

void Daemon::setPaused(bool paused)
{
    m_config->group(u"General"_s).writeEntry("Paused", paused);
    m_config->sync();
    Q_EMIT Changed(u"status"_s);
    m_tray->update();
}

void Daemon::setOption(const QString &key, const QVariant &value)
{
    static const QStringList allowed{u"SyncText"_s, u"SyncImages"_s, u"DeviceName"_s, u"DownloadDir"_s, u"MaxImageMB"_s,
                                     u"MaxFileMB"_s, u"RecentCount"_s, u"ShowTrayIcon"_s, u"StartAtLogin"_s};
    if (!allowed.contains(key))
        return;
    ConfigGroup g = m_config->group(u"General"_s);
    g.writeEntry(key, value);
    m_config->sync();
#ifdef Q_OS_WIN
    if (key == u"StartAtLogin"_s)
        WinShell::setStartAtLogin(value.toBool());
#endif
    if (key == u"DeviceName"_s && configured()) {
        registerDevice([this](const QString &) {
            refreshDevices();
        });
    }
    if (key == u"RecentCount"_s) {
        while (m_recent.size() > std::clamp(value.toInt(), 0, RecentMax))
            m_recent.removeLast();
        Q_EMIT Changed(u"recent"_s);
    }
    Q_EMIT Changed(u"status"_s);
    m_tray->update();
}

// ---------------------------------------------------------------- D-Bus

#if TIDEDROP_KDE
bool Daemon::delayedReply(const std::function<void(Done)> &op)
{
    if (!calledFromDBus())
        return false;
    setDelayedReply(true);
    const QDBusMessage msg = message();
    QDBusConnection conn = connection();
    op([msg, conn](const QString &error) mutable {
        conn.send(msg.createReply(error));
    });
    return true;
}

QString Daemon::Status()
{
    const ConfigGroup g = m_config->group(u"General"_s);
    static const char *states[] = {"loading", "unconfigured", "connecting", "online", "offline", "error"};
    return json(QJsonObject{
        {u"state"_s, QString::fromLatin1(states[int(m_state)])},
        {u"statusText"_s, statusText()},
        {u"configured"_s, configured()},
        {u"online"_s, m_relay->online()},
        {u"paused"_s, paused()},
        {u"server"_s, m_server.toString()},
        {u"deviceId"_s, m_deviceId},
        {u"deviceName"_s, deviceName()},
        {u"syncText"_s, g.readEntry("SyncText", true)},
        {u"syncImages"_s, g.readEntry("SyncImages", true)},
        {u"downloadDir"_s, g.readEntry("DownloadDir", QStandardPaths::writableLocation(QStandardPaths::DownloadLocation))},
        {u"maxImageMB"_s, g.readEntry("MaxImageMB", 25)},
        {u"maxFileMB"_s, g.readEntry("MaxFileMB", 2048)},
        {u"recentCount"_s, g.readEntry("RecentCount", 20)},
        {u"showTrayIcon"_s, g.readEntry("ShowTrayIcon", true)},
        {u"error"_s, m_error},
    });
}

QString Daemon::Devices()
{
    QJsonArray a;
    for (const auto &d : std::as_const(m_devices)) {
        a << QJsonObject{{u"id"_s, d.id},
                         {u"name"_s, d.name},
                         {u"online"_s, d.online || d.id == m_deviceId},
                         {u"lastSeen"_s, double(d.lastSeen)},
                         {u"self"_s, d.id == m_deviceId}};
    }
    return json(a);
}

QString Daemon::RecentItems()
{
    QJsonArray a;
    for (const auto &r : std::as_const(m_recent)) {
        QJsonObject o{{u"id"_s, r.id},
                      {u"type"_s, r.type},
                      {u"from"_s, r.from},
                      {u"incoming"_s, !r.from.isEmpty()},
                      {u"time"_s, double(r.time.toMSecsSinceEpoch())}};
        if (r.type == u"text"_s) {
            o.insert(u"text"_s, r.text.left(300));
        } else if (r.type == u"image"_s) {
            const QImage img = QImage::fromData(r.image).scaled(160, 96, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            QByteArray png;
            QBuffer buf(&png);
            buf.open(QIODevice::WriteOnly);
            img.save(&buf, "PNG");
            o.insert(u"thumbnail"_s, QString(u"data:image/png;base64,"_s + QString::fromLatin1(png.toBase64())));
        } else {
            o.insert(u"path"_s, r.name);
            o.insert(u"text"_s, QFileInfo(r.name).fileName());
        }
        a << o;
    }
    return json(a);
}

QString Daemon::Transfers()
{
    QJsonArray a;
    for (const auto *t : std::as_const(m_transfers)) {
        a << QJsonObject{{u"id"_s, t->id}, {u"name"_s, t->name}, {u"upload"_s, t->upload}, {u"size"_s, double(t->size)}, {u"done"_s, double(t->done)}};
    }
    return json(a);
}

void Daemon::Copy(const QString &id)
{
    copyRecent(id);
}

void Daemon::SendFiles(const QStringList &paths)
{
    sendFiles(paths);
}

void Daemon::SendText(const QString &text)
{
    if (!text.isEmpty() && text.toUtf8().size() <= Crypto::MaxText)
        sendText(text);
}

void Daemon::CancelTransfer(const QString &id)
{
    for (auto *t : std::as_const(m_transfers)) {
        if (t->id == id) {
            t->cancel();
            return;
        }
    }
}

void Daemon::SetPaused(bool paused)
{
    setPaused(paused);
}

void Daemon::SetOption(const QString &key, const QDBusVariant &value)
{
    setOption(key, value.variant());
}

void Daemon::ClearRecent()
{
    m_recent.clear();
    Q_EMIT Changed(u"recent"_s);
    m_tray->update();
}

QString Daemon::PairingLink()
{
    return pairingLink();
}

QString Daemon::Create(const QString &server, const QString &registrationToken)
{
    delayedReply([=, this](Done done) {
        create(server, registrationToken, done);
    });
    return {};
}

QString Daemon::Join(const QString &link)
{
    delayedReply([=, this](Done done) {
        join(link, done);
    });
    return {};
}

QString Daemon::StartPhoneJoin(const QString &server)
{
    QString error;
    const QString link = startPhoneJoin(server, &error);
    return json(error.isEmpty() ? QJsonObject{{u"link"_s, link}} : QJsonObject{{u"error"_s, error}});
}

QString Daemon::PhoneJoinStatus()
{
    static const char *states[] = {"idle", "waiting", "needpin", "failed"};
    return json(QJsonObject{{u"state"_s, QString::fromLatin1(states[int(m_phoneJoin.state)])},
                            {u"link"_s, m_phoneJoin.link},
                            {u"pin"_s, m_phoneJoin.state == PhoneJoin::NeedPin ? m_phoneJoin.pin : QString()},
                            {u"error"_s, m_phoneJoin.error},
                            {u"server"_s, lastServer()}});
}

QString Daemon::AcceptPhoneJoin()
{
    delayedReply([this](Done done) {
        acceptPhoneJoin(done);
    });
    return {};
}

void Daemon::CancelPhoneJoin()
{
    cancelPhoneJoin();
}

QString Daemon::RemoveDevice(const QString &id)
{
    delayedReply([=, this](Done done) {
        removeDevice(id, done);
    });
    return {};
}

QString Daemon::Leave()
{
    delayedReply([this](Done done) {
        leave(done);
    });
    return {};
}
#endif
