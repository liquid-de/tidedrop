// SPDX-License-Identifier: GPL-3.0-or-later
// TideDrop's encryption (PROTOCOL.md), the C++ twin of web/crypto.js.
#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>

#include <memory>
#include <optional>

namespace Crypto
{
constexpr qsizetype ChunkSize = 4 * 1024 * 1024;
constexpr qsizetype StreamOverhead = 17; // crypto_secretstream_xchacha20poly1305_ABYTES
constexpr qsizetype MaxText = 1024 * 1024;

bool init();

QString b64(const QByteArray &bytes);
QByteArray unb64(const QString &text); // empty on bad input
QByteArray randomBytes(qsizetype n);
QString randomId();

struct Group {
    QString groupId;
    QString token;
    QByteArray itemKey;
    QByteArray nameKey;
};
Group derive(const QByteArray &K);

QString sealName(const QByteArray &nameKey, const QString &deviceId, const QString &name);
std::optional<QString> openName(const QByteArray &nameKey, const QString &deviceId, const QString &sealed);

QString sealMeta(const Group &g, const QString &itemId, const QString &sender, const QJsonObject &meta);
std::optional<QJsonObject> openMeta(const Group &g, const QString &itemId, const QString &sender, const QString &sealed);

struct KeyPair {
    QString publicKey;
    QString privateKey;
};
KeyPair newKeyPair();
QString sealKeyFor(const QByteArray &K, const QString &publicKey);
QByteArray openSealedKey(const QString &sealed, const KeyPair &keys); // empty on failure

// Encrypts a file or image chunk by chunk (secretstream, one message per chunk).
class StreamEncryptor
{
public:
    StreamEncryptor();
    ~StreamEncryptor();
    QString fileKey() const;
    QString header() const;
    QByteArray push(const QByteArray &plain, bool last);

private:
    struct State;
    std::unique_ptr<State> d;
};

class StreamDecryptor
{
public:
    StreamDecryptor(const QByteArray &fileKey, const QByteArray &header);
    ~StreamDecryptor();
    bool valid() const;
    // The plaintext, or nullopt if the chunk doesn't decrypt.
    std::optional<QByteArray> pull(const QByteArray &chunk);
    bool finished() const;

private:
    struct State;
    std::unique_ptr<State> d;
};

// Number of chunks and total ciphertext size for a plaintext of `size` bytes.
inline qint64 chunkCount(qint64 size)
{
    return std::max<qint64>(1, (size + ChunkSize - 1) / ChunkSize);
}
inline qint64 cipherSize(qint64 size)
{
    return size + chunkCount(size) * StreamOverhead;
}

struct PairingLink {
    QString origin;
    QByteArray K;
};
QString pairingLink(const QString &origin, const QByteArray &K);
std::optional<PairingLink> parsePairingLink(const QString &link);

// Joining from a computer: the code this computer shows, and a phone's answer to it.
struct JoinAnswer {
    QByteArray K;
    QString pin;
};
QString joinLink(const QString &origin, const QString &publicKey);
std::optional<JoinAnswer> openJoinAnswer(const QString &sealed, const KeyPair &keys);
}
