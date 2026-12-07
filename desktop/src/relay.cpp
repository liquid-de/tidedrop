// SPDX-License-Identifier: GPL-3.0-or-later
#include "relay.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkInformation>
#include <QNetworkReply>
#include <QNetworkRequest>

#include "l10n.h"

Relay::Relay(QNetworkAccessManager *nam, QObject *parent)
    : QObject(parent)
    , m_nam(nam)
{
    m_reconnect.setSingleShot(true);
    connect(&m_reconnect, &QTimer::timeout, this, &Relay::connectPush);

    // The relay pings us too, but a dead connection (sleep, a changed network) only shows when
    // our own ping goes unanswered.
    m_ping.setInterval(30'000);
    m_pongDeadline.setSingleShot(true);
    m_pongDeadline.setInterval(15'000);
    connect(&m_ping, &QTimer::timeout, this, [this] {
        m_ws.ping();
        m_pongDeadline.start();
    });
    connect(&m_ws, &QWebSocket::pong, &m_pongDeadline, &QTimer::stop);
    connect(&m_pongDeadline, &QTimer::timeout, this, [this] {
        m_ws.abort();
    });

    connect(&m_ws, &QWebSocket::connected, this, [this] {
        const QJsonObject auth{{QStringLiteral("type"), QStringLiteral("auth")},
                               {QStringLiteral("group"), m_group.groupId},
                               {QStringLiteral("device"), m_deviceId},
                               {QStringLiteral("token"), m_group.token}};
        m_ws.sendTextMessage(QString::fromUtf8(QJsonDocument(auth).toJson(QJsonDocument::Compact)));
    });
    connect(&m_ws, &QWebSocket::textMessageReceived, this, &Relay::onMessage);
    connect(&m_ws, &QWebSocket::disconnected, this, [this] {
        m_ping.stop();
        m_pongDeadline.stop();
        setReady(false);
        const int code = int(m_ws.closeCode());
        if (code == 4410) {
            Q_EMIT rotated();
            return;
        }
        if (code == 4403) {
            m_wanted = false;
            Q_EMIT removed();
            return;
        }
        if (code == 4401)
            Q_EMIT connectError(i18n("The server didn't accept this device's key."));
        scheduleReconnect();
    });

    if (QNetworkInformation::loadDefaultBackend()) {
        connect(QNetworkInformation::instance(), &QNetworkInformation::reachabilityChanged, this, [this](QNetworkInformation::Reachability r) {
            if (r == QNetworkInformation::Reachability::Online && m_wanted && !m_ready) {
                m_backoff = 1;
                m_ws.abort();
                connectPush();
            }
        });
    }
}

void Relay::setCredentials(const QUrl &server, const Crypto::Group &group, const QString &deviceId)
{
    m_server = server;
    m_group = group;
    m_deviceId = deviceId;
}

void Relay::clearCredentials()
{
    disconnectPush();
    m_server.clear();
    m_group = {};
    m_deviceId.clear();
}

void Relay::connectPush()
{
    m_wanted = true;
    m_reconnect.stop();
    if (m_server.isEmpty() || m_ws.state() != QAbstractSocket::UnconnectedState)
        return;
    QUrl url = m_server;
    url.setScheme(m_server.scheme() == QLatin1String("https") ? QStringLiteral("wss") : QStringLiteral("ws"));
    url.setPath(QStringLiteral("/api/ws"));
    m_ws.open(url);
}

void Relay::disconnectPush()
{
    m_wanted = false;
    m_reconnect.stop();
    m_ping.stop();
    m_ws.close();
    setReady(false);
}

void Relay::scheduleReconnect()
{
    if (!m_wanted)
        return;
    m_reconnect.start(m_backoff * 1000);
    m_backoff = std::min(m_backoff * 2, 60);
}

void Relay::setReady(bool ready)
{
    if (m_ready == ready)
        return;
    m_ready = ready;
    Q_EMIT onlineChanged();
}

void Relay::onMessage(const QString &text)
{
    const QJsonObject msg = QJsonDocument::fromJson(text.toUtf8()).object();
    const QString type = msg.value(QStringLiteral("type")).toString();
    if (type == QLatin1String("ready")) {
        m_backoff = 1;
        m_ping.start();
        setReady(true);
    } else if (type == QLatin1String("item")) {
        Q_EMIT itemArrived(msg.value(QStringLiteral("item")).toObject());
    } else if (type == QLatin1String("deleted")) {
        Q_EMIT itemDeleted(msg.value(QStringLiteral("id")).toString());
    } else if (type == QLatin1String("devices")) {
        Q_EMIT devicesChanged();
    } else if (type == QLatin1String("rotated")) {
        m_wanted = false; // the daemon reconnects with the new key
        m_ws.close();
        Q_EMIT rotated();
    }
}

void Relay::ack(const QString &itemId)
{
    if (m_ready) {
        const QJsonObject msg{{QStringLiteral("type"), QStringLiteral("ack")}, {QStringLiteral("id"), itemId}};
        m_ws.sendTextMessage(QString::fromUtf8(QJsonDocument(msg).toJson(QJsonDocument::Compact)));
    } else {
        sendJson("POST", QStringLiteral("/api/items/%1/ack").arg(itemId), {}, [](const Reply &) { });
    }
}

QNetworkReply *Relay::send(const QByteArray &verb, const QString &path, const QByteArray &body, const QByteArray &contentType, Callback cb)
{
    QUrl url = m_server;
    url.setPath(path);
    QNetworkRequest req(url);
    req.setRawHeader("Authorization", "Bearer " + m_group.token.toLatin1());
    req.setRawHeader("X-TideDrop-Group", m_group.groupId.toLatin1());
    req.setRawHeader("X-TideDrop-Device", m_deviceId.toLatin1());
    if (!contentType.isEmpty())
        req.setHeader(QNetworkRequest::ContentTypeHeader, contentType);
    req.setTransferTimeout(120'000);
    QNetworkReply *reply = m_nam->sendCustomRequest(req, verb, body);
    finish(reply, this, std::move(cb));
    return reply;
}

void Relay::finish(QNetworkReply *reply, QObject *context, Callback cb)
{
    connect(reply, &QNetworkReply::finished, context, [reply, cb = std::move(cb)] {
        reply->deleteLater();
        Reply r;
        r.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        r.bytes = reply->readAll();
        if (reply->header(QNetworkRequest::ContentTypeHeader).toString().startsWith(QLatin1String("application/json"))) {
            const auto doc = QJsonDocument::fromJson(r.bytes);
            r.json = doc.isObject() ? QJsonValue(doc.object()) : QJsonValue(doc.array());
        }
        if (r.status == 0)
            r.error = reply->error() == QNetworkReply::OperationCanceledError ? i18n("Cancelled") : i18n("Can't reach the server: %1", reply->errorString());
        else if (!r.ok())
            r.error = r.json.toObject().value(QStringLiteral("error")).toString(i18n("The server answered %1", r.status));
        cb(r);
    });
}

QNetworkReply *Relay::getJson(const QString &path, Callback cb)
{
    return send("GET", path, {}, {}, std::move(cb));
}

QNetworkReply *Relay::sendJson(const QByteArray &verb, const QString &path, const QJsonObject &body, Callback cb)
{
    return send(verb, path, QJsonDocument(body).toJson(QJsonDocument::Compact), "application/json", std::move(cb));
}

QNetworkReply *Relay::putBytes(const QString &path, const QByteArray &bytes, Callback cb)
{
    return send("PUT", path, bytes, "application/octet-stream", std::move(cb));
}

QNetworkReply *Relay::getBytes(const QString &path, Callback cb)
{
    return send("GET", path, {}, {}, std::move(cb));
}

void Relay::createGroup(QNetworkAccessManager *nam, const QUrl &server, const QString &registrationToken, const Crypto::Group &group, QObject *context,
                        Callback cb)
{
    QUrl url = server;
    url.setPath(QStringLiteral("/api/groups"));
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/json"));
    req.setRawHeader("X-TideDrop-Registration", registrationToken.toUtf8());
    req.setTransferTimeout(30'000);
    const QJsonObject body{{QStringLiteral("groupId"), group.groupId}, {QStringLiteral("token"), group.token}};
    finish(nam->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact)), context, std::move(cb));
}

QNetworkReply *Relay::getJoinAnswer(QNetworkAccessManager *nam, const QUrl &server, const QString &publicKey, QObject *context, Callback cb)
{
    QUrl url = server;
    url.setPath(QStringLiteral("/api/join/") + publicKey);
    QNetworkRequest req(url);
    req.setTransferTimeout(30'000);
    QNetworkReply *reply = nam->get(req);
    finish(reply, context, std::move(cb));
    return reply;
}
