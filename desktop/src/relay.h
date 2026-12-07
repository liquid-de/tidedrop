// SPDX-License-Identifier: GPL-3.0-or-later
// Talks to the TideDrop relay: authenticated HTTP requests and the WebSocket push channel,
// reconnecting with backoff whenever it drops.
#pragma once

#include "crypto.h"

#include <QJsonObject>
#include <QObject>
#include <QTimer>
#include <QUrl>
#include <QWebSocket>

#include <functional>

class QNetworkAccessManager;
class QNetworkReply;

class Relay : public QObject
{
    Q_OBJECT
public:
    // status 0 means the server couldn't be reached; error is a readable message when status
    // isn't 2xx.
    struct Reply {
        int status = 0;
        QJsonValue json;
        QByteArray bytes;
        QString error;
        bool ok() const
        {
            return status >= 200 && status < 300;
        }
    };
    using Callback = std::function<void(const Reply &)>;

    explicit Relay(QNetworkAccessManager *nam, QObject *parent = nullptr);

    void setCredentials(const QUrl &server, const Crypto::Group &group, const QString &deviceId);
    void clearCredentials();
    const QUrl &server() const
    {
        return m_server;
    }

    void connectPush();
    void disconnectPush();
    bool online() const
    {
        return m_ready;
    }

    QNetworkReply *getJson(const QString &path, Callback cb);
    QNetworkReply *sendJson(const QByteArray &verb, const QString &path, const QJsonObject &body, Callback cb);
    QNetworkReply *putBytes(const QString &path, const QByteArray &bytes, Callback cb);
    QNetworkReply *getBytes(const QString &path, Callback cb);
    void ack(const QString &itemId);

    // POST /api/groups, which needs no device credentials.
    static void createGroup(QNetworkAccessManager *nam, const QUrl &server, const QString &registrationToken, const Crypto::Group &group,
                            QObject *context, Callback cb);
    // GET /api/join/<publicKey>, which needs no credentials: a phone's answer to this computer's
    // pairing code, 404 until there is one.
    static QNetworkReply *getJoinAnswer(QNetworkAccessManager *nam, const QUrl &server, const QString &publicKey, QObject *context, Callback cb);

Q_SIGNALS:
    void onlineChanged();
    void itemArrived(const QJsonObject &item);
    void itemDeleted(const QString &id);
    void devicesChanged();
    void rotated();      // the group key changed (fetch /api/rotation)
    void removed();      // this device was removed from the group
    void connectError(const QString &message);

private:
    QNetworkReply *send(const QByteArray &verb, const QString &path, const QByteArray &body, const QByteArray &contentType, Callback cb);
    static void finish(QNetworkReply *reply, QObject *context, Callback cb);
    void scheduleReconnect();
    void setReady(bool ready);
    void onMessage(const QString &text);

    QNetworkAccessManager *m_nam;
    QUrl m_server;
    Crypto::Group m_group;
    QString m_deviceId;
    QWebSocket m_ws;
    QTimer m_reconnect;
    QTimer m_ping;
    QTimer m_pongDeadline;
    int m_backoff = 1;
    bool m_wanted = false;
    bool m_ready = false;
};
