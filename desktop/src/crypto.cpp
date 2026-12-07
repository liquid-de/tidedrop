// SPDX-License-Identifier: GPL-3.0-or-later
#include "crypto.h"

#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrl>

#include <sodium.h>

namespace Crypto
{
static const unsigned char *u(const QByteArray &b)
{
    return reinterpret_cast<const unsigned char *>(b.constData());
}
static unsigned char *u(QByteArray &b)
{
    return reinterpret_cast<unsigned char *>(b.data());
}

bool init()
{
    return sodium_init() >= 0;
}

QString b64(const QByteArray &bytes)
{
    return QString::fromLatin1(bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

QByteArray unb64(const QString &text)
{
    static const QRegularExpression valid(QStringLiteral("^[A-Za-z0-9_-]*$"));
    if (!valid.match(text).hasMatch())
        return {};
    auto r = QByteArray::fromBase64Encoding(text.toLatin1(), QByteArray::Base64UrlEncoding | QByteArray::AbortOnBase64DecodingErrors);
    return r ? *r : QByteArray();
}

QByteArray randomBytes(qsizetype n)
{
    QByteArray b(n, Qt::Uninitialized);
    randombytes_buf(b.data(), size_t(n));
    return b;
}

QString randomId()
{
    return b64(randomBytes(16));
}

static QByteArray kdf(const QByteArray &K, quint64 id, const char ctx[9])
{
    QByteArray out(32, Qt::Uninitialized);
    crypto_kdf_derive_from_key(u(out), 32, id, ctx, u(K));
    return out;
}

Group derive(const QByteArray &K)
{
    Group g;
    g.groupId = b64(kdf(K, 1, "tdgroup_").left(16));
    g.token = b64(kdf(K, 2, "tdauth__"));
    g.itemKey = kdf(K, 3, "tditem__");
    g.nameKey = kdf(K, 4, "tdname__");
    return g;
}

static QString seal(const QByteArray &key, const QByteArray &plain, const QByteArray &ad)
{
    constexpr int N = crypto_aead_xchacha20poly1305_ietf_NPUBBYTES;
    QByteArray out(N + plain.size() + crypto_aead_xchacha20poly1305_ietf_ABYTES, Qt::Uninitialized);
    randombytes_buf(out.data(), N);
    unsigned long long len = 0;
    crypto_aead_xchacha20poly1305_ietf_encrypt(u(out) + N, &len, u(plain), plain.size(), u(ad), ad.size(), nullptr, u(out), u(key));
    out.truncate(N + qsizetype(len));
    return b64(out);
}

static std::optional<QByteArray> open(const QByteArray &key, const QString &sealed, const QByteArray &ad)
{
    constexpr int N = crypto_aead_xchacha20poly1305_ietf_NPUBBYTES;
    const QByteArray in = unb64(sealed);
    if (in.size() < N + crypto_aead_xchacha20poly1305_ietf_ABYTES)
        return std::nullopt;
    QByteArray out(in.size() - N - crypto_aead_xchacha20poly1305_ietf_ABYTES, Qt::Uninitialized);
    unsigned long long len = 0;
    if (crypto_aead_xchacha20poly1305_ietf_decrypt(u(out), &len, nullptr, u(in) + N, in.size() - N, u(ad), ad.size(), u(in), u(key)) != 0)
        return std::nullopt;
    out.truncate(qsizetype(len));
    return out;
}

QString sealName(const QByteArray &nameKey, const QString &deviceId, const QString &name)
{
    return seal(nameKey, name.toUtf8(), QByteArrayLiteral("tidedrop:name:") + deviceId.toLatin1());
}

std::optional<QString> openName(const QByteArray &nameKey, const QString &deviceId, const QString &sealed)
{
    auto r = open(nameKey, sealed, QByteArrayLiteral("tidedrop:name:") + deviceId.toLatin1());
    if (!r)
        return std::nullopt;
    return QString::fromUtf8(*r);
}

static QByteArray metaAd(const Group &g, const QString &itemId, const QString &sender)
{
    return QStringLiteral("tidedrop:item:%1:%2:%3").arg(g.groupId, itemId, sender).toLatin1();
}

QString sealMeta(const Group &g, const QString &itemId, const QString &sender, const QJsonObject &meta)
{
    return seal(g.itemKey, QJsonDocument(meta).toJson(QJsonDocument::Compact), metaAd(g, itemId, sender));
}

std::optional<QJsonObject> openMeta(const Group &g, const QString &itemId, const QString &sender, const QString &sealed)
{
    auto r = open(g.itemKey, sealed, metaAd(g, itemId, sender));
    if (!r)
        return std::nullopt;
    QJsonParseError err;
    const auto doc = QJsonDocument::fromJson(*r, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return std::nullopt;
    return doc.object();
}

KeyPair newKeyPair()
{
    QByteArray pk(crypto_box_PUBLICKEYBYTES, Qt::Uninitialized), sk(crypto_box_SECRETKEYBYTES, Qt::Uninitialized);
    crypto_box_keypair(u(pk), u(sk));
    return {b64(pk), b64(sk)};
}

QString sealKeyFor(const QByteArray &K, const QString &publicKey)
{
    const QByteArray pk = unb64(publicKey);
    if (pk.size() != crypto_box_PUBLICKEYBYTES)
        return {};
    QByteArray out(K.size() + crypto_box_SEALBYTES, Qt::Uninitialized);
    crypto_box_seal(u(out), u(K), K.size(), u(pk));
    return b64(out);
}

QByteArray openSealedKey(const QString &sealed, const KeyPair &keys)
{
    const QByteArray in = unb64(sealed), pk = unb64(keys.publicKey), sk = unb64(keys.privateKey);
    if (in.size() != 32 + crypto_box_SEALBYTES || pk.size() != crypto_box_PUBLICKEYBYTES || sk.size() != crypto_box_SECRETKEYBYTES)
        return {};
    QByteArray out(32, Qt::Uninitialized);
    if (crypto_box_seal_open(u(out), u(in), in.size(), u(pk), u(sk)) != 0)
        return {};
    return out;
}

struct StreamEncryptor::State {
    crypto_secretstream_xchacha20poly1305_state st;
    QByteArray key;
    QByteArray header;
};

StreamEncryptor::StreamEncryptor()
    : d(new State)
{
    d->key.resize(crypto_secretstream_xchacha20poly1305_KEYBYTES);
    crypto_secretstream_xchacha20poly1305_keygen(u(d->key));
    d->header.resize(crypto_secretstream_xchacha20poly1305_HEADERBYTES);
    crypto_secretstream_xchacha20poly1305_init_push(&d->st, u(d->header), u(d->key));
}

StreamEncryptor::~StreamEncryptor()
{
    sodium_memzero(d->key.data(), d->key.size());
}

QString StreamEncryptor::fileKey() const
{
    return b64(d->key);
}

QString StreamEncryptor::header() const
{
    return b64(d->header);
}

QByteArray StreamEncryptor::push(const QByteArray &plain, bool last)
{
    QByteArray out(plain.size() + crypto_secretstream_xchacha20poly1305_ABYTES, Qt::Uninitialized);
    unsigned long long len = 0;
    crypto_secretstream_xchacha20poly1305_push(&d->st, u(out), &len, u(plain), plain.size(), nullptr, 0,
                                               last ? crypto_secretstream_xchacha20poly1305_TAG_FINAL : crypto_secretstream_xchacha20poly1305_TAG_MESSAGE);
    out.truncate(qsizetype(len));
    return out;
}

struct StreamDecryptor::State {
    crypto_secretstream_xchacha20poly1305_state st;
    bool valid = false;
    bool finished = false;
};

StreamDecryptor::StreamDecryptor(const QByteArray &fileKey, const QByteArray &header)
    : d(new State)
{
    d->valid = fileKey.size() == crypto_secretstream_xchacha20poly1305_KEYBYTES && header.size() == crypto_secretstream_xchacha20poly1305_HEADERBYTES
        && crypto_secretstream_xchacha20poly1305_init_pull(&d->st, u(header), u(fileKey)) == 0;
}

StreamDecryptor::~StreamDecryptor() = default;

bool StreamDecryptor::valid() const
{
    return d->valid;
}

bool StreamDecryptor::finished() const
{
    return d->finished;
}

std::optional<QByteArray> StreamDecryptor::pull(const QByteArray &chunk)
{
    if (!d->valid || d->finished || chunk.size() < crypto_secretstream_xchacha20poly1305_ABYTES)
        return std::nullopt;
    QByteArray out(chunk.size() - crypto_secretstream_xchacha20poly1305_ABYTES, Qt::Uninitialized);
    unsigned long long len = 0;
    unsigned char tag = 0;
    if (crypto_secretstream_xchacha20poly1305_pull(&d->st, u(out), &len, &tag, u(chunk), chunk.size(), nullptr, 0) != 0)
        return std::nullopt;
    if (tag == crypto_secretstream_xchacha20poly1305_TAG_FINAL)
        d->finished = true;
    out.truncate(qsizetype(len));
    return out;
}

QString pairingLink(const QString &origin, const QByteArray &K)
{
    QString o = origin;
    while (o.endsWith(QLatin1Char('/')))
        o.chop(1);
    return o + QStringLiteral("/#pair=") + b64(K);
}

std::optional<PairingLink> parsePairingLink(const QString &link)
{
    const QUrl url(link.trimmed());
    if (!url.isValid() || (url.scheme() != QLatin1String("https") && url.scheme() != QLatin1String("http")))
        return std::nullopt;
    static const QRegularExpression re(QStringLiteral("(?:^|&)pair=([A-Za-z0-9_-]+)"));
    const auto m = re.match(url.fragment(QUrl::FullyEncoded));
    if (!m.hasMatch())
        return std::nullopt;
    const QByteArray K = unb64(m.captured(1));
    if (K.size() != 32)
        return std::nullopt;
    QUrl origin;
    origin.setScheme(url.scheme());
    origin.setHost(url.host());
    origin.setPort(url.port());
    return PairingLink{origin.toString(), K};
}

QString joinLink(const QString &origin, const QString &publicKey)
{
    QString o = origin;
    while (o.endsWith(QLatin1Char('/')))
        o.chop(1);
    return o + QStringLiteral("/#join=") + publicKey;
}

std::optional<JoinAnswer> openJoinAnswer(const QString &sealed, const KeyPair &keys)
{
    const QByteArray in = unb64(sealed), pk = unb64(keys.publicKey), sk = unb64(keys.privateKey);
    if (in.size() <= qsizetype(crypto_box_SEALBYTES) || in.size() > 4096 || pk.size() != crypto_box_PUBLICKEYBYTES
        || sk.size() != crypto_box_SECRETKEYBYTES)
        return std::nullopt;
    QByteArray out(in.size() - crypto_box_SEALBYTES, Qt::Uninitialized);
    if (crypto_box_seal_open(u(out), u(in), in.size(), u(pk), u(sk)) != 0)
        return std::nullopt;
    const QJsonObject a = QJsonDocument::fromJson(out).object();
    sodium_memzero(out.data(), out.size());
    JoinAnswer answer{unb64(a.value(QStringLiteral("key")).toString()), a.value(QStringLiteral("pin")).toString()};
    static const QRegularExpression digits(QStringLiteral("^[0-9]{4,12}$"));
    if (answer.K.size() != 32 || !digits.match(answer.pin).hasMatch())
        return std::nullopt;
    return answer;
}
}
