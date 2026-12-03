// SPDX-License-Identifier: GPL-3.0-or-later
#include "transfers.h"

#include <QDateTime>
#include <QIODevice>
#include <QNetworkReply>

#include <KLocalizedString>

Upload::Upload(Relay *relay, const Crypto::Group &group, const QString &deviceId, const QString &kind, QJsonObject meta, QIODevice *source, QObject *parent)
    : Transfer(parent)
    , m_relay(relay)
    , m_group(group)
    , m_deviceId(deviceId)
    , m_kind(kind)
    , m_meta(std::move(meta))
    , m_source(source)
{
    upload = true;
    id = Crypto::randomId();
    size = m_source->size();
    name = m_meta.value(QStringLiteral("name")).toString();
    m_chunks = Crypto::chunkCount(size);
}

void Upload::start()
{
    m_meta.insert(QStringLiteral("size"), double(size));
    m_meta.insert(QStringLiteral("fileKey"), m_enc.fileKey());
    m_meta.insert(QStringLiteral("header"), m_enc.header());
    m_meta.insert(QStringLiteral("created"), double(QDateTime::currentMSecsSinceEpoch()));
    const QJsonObject item{{QStringLiteral("id"), id},
                           {QStringLiteral("kind"), m_kind},
                           {QStringLiteral("meta"), Crypto::sealMeta(m_group, id, m_deviceId, m_meta)},
                           {QStringLiteral("chunks"), double(m_chunks)},
                           {QStringLiteral("size"), double(Crypto::cipherSize(size))}};
    m_reply = m_relay->sendJson("POST", QStringLiteral("/api/items"), item, [this](const Relay::Reply &r) {
        if (m_cancelled)
            return;
        if (!r.ok())
            return fail(r.error);
        recipients = r.json.toObject().value(QStringLiteral("recipients")).toInt();
        if (recipients == 0) {
            Q_EMIT finished({});
            return;
        }
        sendChunk();
    });
}

void Upload::sendChunk()
{
    const QByteArray plain = m_source->read(Crypto::ChunkSize);
    const bool last = m_next == m_chunks - 1;
    if (plain.size() != std::min<qint64>(Crypto::ChunkSize, size - done))
        return fail(i18n("The file changed or couldn't be read while sending."));
    const QByteArray chunk = m_enc.push(plain, last);
    m_reply = m_relay->putBytes(QStringLiteral("/api/blobs/%1/%2").arg(id).arg(m_next), chunk, [this, n = plain.size(), last](const Relay::Reply &r) {
        if (m_cancelled)
            return;
        if (!r.ok())
            return fail(r.error);
        done += n;
        ++m_next;
        Q_EMIT progress();
        if (last)
            Q_EMIT finished({});
        else
            sendChunk();
    });
}

void Upload::cancel()
{
    m_cancelled = true;
    if (m_reply)
        m_reply->abort();
    Q_EMIT finished(i18n("Cancelled"));
}

void Upload::fail(const QString &error)
{
    m_cancelled = true;
    Q_EMIT finished(error.isEmpty() ? i18n("Sending failed") : error);
}

Download::Download(Relay *relay, const QJsonObject &item_, const QJsonObject &meta_, const QString &path_, QObject *parent)
    : Transfer(parent)
    , path(path_)
    , item(item_)
    , meta(meta_)
    , m_relay(relay)
{
    id = item.value(QStringLiteral("id")).toString();
    name = meta.value(QStringLiteral("name")).toString();
    size = qint64(meta.value(QStringLiteral("size")).toDouble());
    m_chunks = item.value(QStringLiteral("chunks")).toInteger();
    m_dec = std::make_unique<Crypto::StreamDecryptor>(Crypto::unb64(meta.value(QStringLiteral("fileKey")).toString()),
                                                      Crypto::unb64(meta.value(QStringLiteral("header")).toString()));
}

void Download::start()
{
    if (!m_dec->valid() || m_chunks < 1)
        return fail(i18n("The item is damaged."), true);
    if (!path.isEmpty()) {
        m_file = std::make_unique<QSaveFile>(path);
        if (!m_file->open(QIODevice::WriteOnly))
            return fail(i18n("Can't write %1: %2", path, m_file->errorString()), false);
    }
    fetchChunk();
}

void Download::fetchChunk()
{
    m_reply = m_relay->getBytes(QStringLiteral("/api/blobs/%1/%2").arg(id).arg(m_next), [this](const Relay::Reply &r) {
        if (m_cancelled)
            return;
        if (r.status == 404)
            return fail(i18n("The item is no longer on the server."), true);
        if (!r.ok())
            return fail(r.error, false);
        const auto plain = m_dec->pull(r.bytes);
        if (!plain)
            return fail(i18n("The item didn't decrypt; it may have been tampered with."), true);
        if (m_file) {
            if (m_file->write(*plain) != plain->size())
                return fail(i18n("Can't write %1: %2", path, m_file->errorString()), false);
        } else {
            data += *plain;
        }
        done += plain->size();
        ++m_next;
        Q_EMIT progress();
        if (m_next < m_chunks) {
            if (m_dec->finished())
                return fail(i18n("The item is damaged."), true);
            return fetchChunk();
        }
        if (!m_dec->finished())
            return fail(i18n("The item was cut short."), true);
        if (m_file && !m_file->commit())
            return fail(i18n("Can't save %1: %2", path, m_file->errorString()), false);
        Q_EMIT finished({});
    });
}

void Download::cancel()
{
    m_cancelled = true;
    if (m_reply)
        m_reply->abort();
    if (m_file)
        m_file->cancelWriting();
    Q_EMIT finished(i18n("Cancelled"));
}

void Download::fail(const QString &error, bool permanent)
{
    m_cancelled = true;
    permanentFailure = permanent;
    if (m_file)
        m_file->cancelWriting();
    Q_EMIT finished(error);
}
