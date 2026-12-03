// SPDX-License-Identifier: GPL-3.0-or-later
// Images and files: encrypted and sent chunk by chunk, or fetched and decrypted chunk by chunk.
#pragma once

#include "crypto.h"
#include "relay.h"

#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QSaveFile>

#include <memory>

class QIODevice;

class Transfer : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;
    QString id;
    QString name;
    bool upload = false;
    qint64 size = 0;     // plaintext bytes
    qint64 done = 0;     // plaintext bytes so far
    virtual void cancel() = 0;

Q_SIGNALS:
    void progress();
    // error is empty on success.
    void finished(const QString &error);
};

class Upload : public Transfer
{
    Q_OBJECT
public:
    // kind "clip" or "file"; meta holds type/name/mime (fileKey, header, size and created are
    // added here). Takes ownership of source, which must be open for reading.
    Upload(Relay *relay, const Crypto::Group &group, const QString &deviceId, const QString &kind, QJsonObject meta, QIODevice *source,
           QObject *parent = nullptr);
    void start();
    void cancel() override;
    int recipients = 0;

private:
    void sendChunk();
    void fail(const QString &error);

    Relay *m_relay;
    Crypto::Group m_group;
    QString m_deviceId;
    QString m_kind;
    QJsonObject m_meta;
    std::unique_ptr<QIODevice> m_source;
    Crypto::StreamEncryptor m_enc;
    qint64 m_chunks = 0;
    qint64 m_next = 0;
    QPointer<QNetworkReply> m_reply;
    bool m_cancelled = false;
};

class Download : public Transfer
{
    Q_OBJECT
public:
    // To memory when path is empty (clipboard images), otherwise to that file.
    Download(Relay *relay, const QJsonObject &item, const QJsonObject &meta, const QString &path, QObject *parent = nullptr);
    void start();
    void cancel() override;
    QByteArray data;       // the plaintext, when downloading to memory
    QString path;
    QJsonObject item;
    QJsonObject meta;
    bool permanentFailure = false; // the item can never be read; ack it so the server drops it

private:
    void fetchChunk();
    void fail(const QString &error, bool permanent);

    Relay *m_relay;
    std::unique_ptr<Crypto::StreamDecryptor> m_dec;
    std::unique_ptr<QSaveFile> m_file;
    qint64 m_chunks = 0;
    qint64 m_next = 0;
    QPointer<QNetworkReply> m_reply;
    bool m_cancelled = false;
};
