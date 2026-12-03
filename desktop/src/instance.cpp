// SPDX-License-Identifier: GPL-3.0-or-later
#include "instance.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QPointer>
#include <QStandardPaths>
#include <QThread>

using namespace Qt::Literals::StringLiterals;

namespace
{
constexpr qint64 MaxRequest = 1024 * 1024; // a lot of file paths

QString privateDir()
{
#ifdef Q_OS_WIN
    return QStandardPaths::writableLocation(QStandardPaths::TempLocation); // per user
#else
    return QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
#endif
}

QString serverName()
{
#ifdef Q_OS_WIN
    // A named pipe; their names are shared by everyone on the PC.
    return u"tidedrop-"_s + qEnvironmentVariable("USERNAME");
#else
    return QDir(privateDir()).filePath(u"tidedrop.socket"_s);
#endif
}

QByteArray line(const QJsonObject &o)
{
    return QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n';
}
}

Instance::Instance(QObject *parent)
    : QObject(parent)
    , m_server(new QLocalServer(this))
{
}

Instance::~Instance() = default;

bool Instance::claim(Handler handler)
{
    QDir().mkpath(privateDir());
    m_lock = std::make_unique<QLockFile>(QDir(privateDir()).filePath(u"tidedrop.lock"_s));
    m_lock->setStaleLockTime(0); // only a crashed process's lock is stale; QLockFile checks the PID
    if (!m_lock->tryLock(0))
        return false;

    m_handler = std::move(handler);
    QLocalServer::removeServer(serverName()); // left behind by one that crashed
    m_server->setSocketOptions(QLocalServer::UserAccessOption);
    if (!m_server->listen(serverName()))
        qWarning() << "tidedropd: can't take requests from other starts:" << m_server->errorString();

    connect(m_server, &QLocalServer::newConnection, this, [this] {
        while (QLocalSocket *socket = m_server->nextPendingConnection()) {
            connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QLocalSocket::readyRead, socket, [this, socket] {
                if (!socket->canReadLine()) {
                    if (socket->bytesAvailable() > MaxRequest)
                        socket->abort();
                    return;
                }
                const QJsonObject request = QJsonDocument::fromJson(socket->readLine(MaxRequest)).object();
                disconnect(socket, &QLocalSocket::readyRead, nullptr, nullptr);
                m_handler(request, [socket = QPointer<QLocalSocket>(socket)](const QString &error) {
                    if (!socket)
                        return;
                    socket->write(line({{u"error"_s, error}}));
                    socket->disconnectFromServer();
                });
            });
        }
    });
    return true;
}

std::optional<QString> Instance::forward(const QJsonObject &request, int timeoutMs)
{
    // The running one may have only just started (two files sent at once start two copies).
    QLocalSocket socket;
    const QDeadlineTimer connectDeadline(5000);
    while (true) {
        socket.connectToServer(serverName());
        if (socket.waitForConnected(500))
            break;
        if (connectDeadline.hasExpired())
            return std::nullopt;
        QThread::msleep(100);
    }
    socket.write(line(request));
    if (!socket.waitForBytesWritten(5000))
        return std::nullopt;
    const QDeadlineTimer replyDeadline(timeoutMs);
    while (!socket.canReadLine()) {
        if (replyDeadline.hasExpired() || !socket.waitForReadyRead(int(std::max<qint64>(replyDeadline.remainingTime(), 1))))
            return std::nullopt;
    }
    return QJsonDocument::fromJson(socket.readLine(MaxRequest)).object().value(u"error"_s).toString();
}
