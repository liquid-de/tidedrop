// SPDX-License-Identifier: GPL-3.0-or-later
// tidedropd's core: watches the clipboard and sends what's copied, puts what arrives on the
// clipboard or in Downloads, keeps the device list, and (in the KDE build) offers all of it on
// D-Bus (org.kde.tidedrop /TideDrop) for the Liquid Shell top bar, Liquid Settings and the tray.
#pragma once

#include "crypto.h"
#include "relay.h"
#include "settings.h"

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <QUrl>

#if TIDEDROP_KDE
#include <QDBusContext>
#include <QDBusVariant>
#endif

#include <functional>

class QDBusServiceWatcher;
class QNetworkAccessManager;
class QNetworkReply;
class Transfer;
class Tray;

class Daemon : public QObject
#if TIDEDROP_KDE
    , protected QDBusContext
#endif
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.tidedrop")
public:
    enum class State { Loading, Unconfigured, Connecting, Online, Offline, Error };

    struct Device {
        QString id;
        QString name;
        QString publicKey;
        bool online = false;
        qint64 lastSeen = 0;
    };
    struct Recent {
        QString id;
        QString type;          // text, image, file
        QString text;          // text items
        QByteArray image;      // PNG, image items
        QString name;          // file items: the saved path
        QString from;          // device name, empty for this device
        QDateTime time;
    };

    explicit Daemon(QObject *parent = nullptr);
    ~Daemon() override;
    void start();

    State state() const
    {
        return m_state;
    }
    bool configured() const
    {
        return !m_K.isEmpty();
    }
    bool paused() const;
    QString statusText() const;
    QString deviceId() const
    {
        return m_deviceId;
    }
    QString deviceName() const;
    const QList<Device> &devices() const
    {
        return m_devices;
    }
    const QList<Recent> &recent() const
    {
        return m_recent;
    }
    QUrl server() const
    {
        return m_server;
    }
    ConfigPtr config() const
    {
        return m_config;
    }
    Tray *tray() const
    {
        return m_tray;
    }

    using Done = std::function<void(const QString &error)>;
    void create(const QString &server, const QString &registrationToken, Done done);
    void join(const QString &link, Done done);

    // Pairing with a phone that's already set up (PROTOCOL.md, "Joining from a computer"): this
    // computer shows a code, the phone answers with the group key and shows a PIN, and the key
    // is only used once the user has seen the same PIN here and accepted it.
    enum class PhoneJoin { Idle, Waiting, NeedPin, Failed };
    // Starts showing a code (replacing an earlier one) and returns its link, or sets *error.
    // A code that isn't answered in time is replaced by a new one (Changed("phonejoin")).
    QString startPhoneJoin(const QString &server, QString *error);
    // The PIN matches the phone's: join with the key the phone sent.
    void acceptPhoneJoin(Done done);
    void cancelPhoneJoin();
    PhoneJoin phoneJoinState() const
    {
        return m_phoneJoin.state;
    }
    QString phoneJoinError() const
    {
        return m_phoneJoin.error;
    }
    QString phoneJoinLink() const
    {
        return m_phoneJoin.link;
    }
    QString phoneJoinPin() const
    {
        return m_phoneJoin.pin;
    }
    // The server this computer used last, or the default one; empty if neither.
    QString lastServer() const;
    void removeDevice(const QString &id, Done done);
    void leave(Done done);
    void sendFiles(const QStringList &paths);
    void copyRecent(const QString &id);
    void setPaused(bool paused);
    void setOption(const QString &key, const QVariant &value);
    QString pairingLink() const;
    bool barPresent() const;
    // A desktop notification. path: a received file, offered to open or show in its folder.
    void notify(const QString &event, const QString &title, const QString &text, const QString &path = {});

#if TIDEDROP_KDE
public Q_SLOTS:
    // D-Bus. JSON strings keep the interface easy to use from C++, QML and the shell.
    Q_SCRIPTABLE QString Status();
    Q_SCRIPTABLE QString Devices();
    Q_SCRIPTABLE QString RecentItems();
    Q_SCRIPTABLE QString Transfers();
    Q_SCRIPTABLE void Copy(const QString &id);
    Q_SCRIPTABLE void SendFiles(const QStringList &paths);
    Q_SCRIPTABLE void SendText(const QString &text);
    Q_SCRIPTABLE void CancelTransfer(const QString &id);
    Q_SCRIPTABLE void SetPaused(bool paused);
    Q_SCRIPTABLE void SetOption(const QString &key, const QDBusVariant &value);
    Q_SCRIPTABLE void ClearRecent();
    Q_SCRIPTABLE QString PairingLink();
    // These return an error message, empty on success.
    Q_SCRIPTABLE QString Create(const QString &server, const QString &registrationToken);
    Q_SCRIPTABLE QString Join(const QString &link);
    // Pairing with a phone. StartPhoneJoin (empty server: the last or default one) returns
    // {link} or {error}; PhoneJoinStatus returns {state: idle|waiting|needpin|failed, link, pin,
    // error, server}, and Changed("phonejoin") says when it changes. AcceptPhoneJoin, once the
    // user has seen the phone show the same PIN, returns an error message, empty once set up.
    Q_SCRIPTABLE QString StartPhoneJoin(const QString &server);
    Q_SCRIPTABLE QString PhoneJoinStatus();
    Q_SCRIPTABLE QString AcceptPhoneJoin();
    Q_SCRIPTABLE void CancelPhoneJoin();
    Q_SCRIPTABLE QString RemoveDevice(const QString &id);
    Q_SCRIPTABLE QString Leave();
#endif

Q_SIGNALS:
    // what: status, devices, recent, transfers, phonejoin
    Q_SCRIPTABLE void Changed(const QString &what);

private:
    void setState(State s, const QString &error = {});
    void loadSecrets();
    void applyKey(const QByteArray &K);
    void saveSecrets(const QByteArray &K, Done done);
    void wipe();
    void registerDevice(Done done);
    void joinWithKey(const QUrl &server, const QByteArray &K, Done done);
    void pollPhoneJoin();
    void newPhoneJoinCode();
    void setPhoneJoin(PhoneJoin state, const QString &error = {});
    void refreshDevices();
    void fetchWaiting();
    void onItem(const QJsonObject &item);
    void onRotated();
    void onRemoved();
    void receiveText(const QJsonObject &item, const QJsonObject &meta);
    void receiveBlob(const QJsonObject &item, const QJsonObject &meta);
    void finishItem(const QString &id);
    void onClipboardChanged();
    void sendText(const QString &text);
    void sendImage(const QByteArray &png);
    void addTransfer(Transfer *t);
    void addRecent(Recent r);
    QString nameOf(const QString &deviceId) const;
    QString uniqueDownloadPath(const QString &name) const;
    void putOnClipboard(const QString &itemId, const QString &text, const QByteArray &png);
    void emitTransfersThrottled();
#if TIDEDROP_KDE
    bool delayedReply(const std::function<void(Done)> &op);
#endif

    ConfigPtr m_config;
    QNetworkAccessManager *m_nam;
    Relay *m_relay;
    Tray *m_tray = nullptr;
#if TIDEDROP_KDE
    QDBusServiceWatcher *m_barWatcher;
#endif

    State m_state = State::Loading;
    QString m_error;
    QByteArray m_K;
    Crypto::Group m_group;
    Crypto::KeyPair m_keys;
    QString m_deviceId;
    QUrl m_server;

    QList<Device> m_devices;
    QList<Recent> m_recent;
    QList<Transfer *> m_transfers;
    QSet<QString> m_handled;            // item ids being or already handled
    QByteArray m_lastClip;              // hash of what's on the clipboard because of us
    QString m_pendingText;              // copied while offline; sent when back
    QTimer m_clipDebounce;
    QTimer m_transferThrottle;

    struct {
        PhoneJoin state = PhoneJoin::Idle;
        QString error;
        QUrl server;
        QString link;
        Crypto::KeyPair keys;        // one-time, for this code only
        QByteArray K;                // the phone's answer, until the PIN is typed
        QString pin;
        QDateTime expires;
        QNetworkReply *reply = nullptr;
        QTimer poll;
    } m_phoneJoin;
#if TIDEDROP_KDE
    // The D-Bus client showing the code, if it's shown elsewhere: the code goes when it does.
    QDBusServiceWatcher *m_phoneJoinClient;
#endif
};
