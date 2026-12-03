// SPDX-License-Identifier: GPL-3.0-or-later
// Without D-Bus (the Windows build): makes sure only one tidedropd runs for this user, and lets
// a second start (Send to, --join, opening it again from the Start menu) hand its request to the
// running one over a local socket. A request is one line of JSON, the reply {"error": "…"}.
#pragma once

#include <QJsonObject>
#include <QObject>

#include <functional>
#include <memory>
#include <optional>

class QLocalServer;
class QLockFile;

class Instance : public QObject
{
    Q_OBJECT
public:
    using Reply = std::function<void(const QString &error)>;
    using Handler = std::function<void(const QJsonObject &request, Reply reply)>;

    explicit Instance(QObject *parent = nullptr);
    ~Instance() override;

    // True when this is now the running tidedropd, listening for requests; false when another
    // one already is.
    bool claim(Handler handler);

    // Sends request to the running tidedropd and waits for its reply (error, empty on success).
    // Nothing when it can't be reached.
    static std::optional<QString> forward(const QJsonObject &request, int timeoutMs);

private:
    std::unique_ptr<QLockFile> m_lock;
    QLocalServer *m_server;
    Handler m_handler;
};
