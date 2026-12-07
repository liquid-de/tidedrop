// SPDX-License-Identifier: GPL-3.0-or-later
// Checks the C++ crypto against test-vectors.json, made by the JavaScript side
// (server/scripts/make-vectors.js), so both read and write the same format.
#include "crypto.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

using namespace Qt::Literals::StringLiterals;

class CryptoTest : public QObject
{
    Q_OBJECT
    QJsonObject v;

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(Crypto::init());
        QFile f(QStringLiteral(TEST_VECTORS));
        QVERIFY(f.open(QIODevice::ReadOnly));
        v = QJsonDocument::fromJson(f.readAll()).object();
        QVERIFY(!v.isEmpty());
    }

    void derive()
    {
        const auto g = Crypto::derive(Crypto::unb64(v[u"groupKey"_s].toString()));
        const auto d = v[u"derived"_s].toObject();
        QCOMPARE(g.groupId, d[u"groupId"_s].toString());
        QCOMPARE(g.token, d[u"token"_s].toString());
        QCOMPARE(Crypto::b64(g.itemKey), d[u"itemKey"_s].toString());
        QCOMPARE(Crypto::b64(g.nameKey), d[u"nameKey"_s].toString());
    }

    void meta()
    {
        const auto g = Crypto::derive(Crypto::unb64(v[u"groupKey"_s].toString()));
        const auto m = v[u"meta"_s].toObject();
        const auto opened = Crypto::openMeta(g, m[u"itemId"_s].toString(), m[u"deviceId"_s].toString(), m[u"sealed"_s].toString());
        QVERIFY(opened);
        QCOMPARE(*opened, QJsonDocument::fromJson(m[u"plaintext"_s].toString().toUtf8()).object());
        // Wrong sender: the additional data no longer matches.
        QVERIFY(!Crypto::openMeta(g, m[u"itemId"_s].toString(), m[u"itemId"_s].toString(), m[u"sealed"_s].toString()));
        // Round trip.
        const QString sealed = Crypto::sealMeta(g, u"item"_s, u"dev"_s, *opened);
        QCOMPARE(*Crypto::openMeta(g, u"item"_s, u"dev"_s, sealed), *opened);
    }

    void name()
    {
        const auto g = Crypto::derive(Crypto::unb64(v[u"groupKey"_s].toString()));
        const auto n = v[u"name"_s].toObject();
        QCOMPARE(Crypto::openName(g.nameKey, n[u"deviceId"_s].toString(), n[u"sealed"_s].toString()).value_or(QString()), n[u"plaintext"_s].toString());
    }

    void stream()
    {
        const auto s = v[u"stream"_s].toObject();
        Crypto::StreamDecryptor dec(Crypto::unb64(s[u"fileKey"_s].toString()), Crypto::unb64(s[u"header"_s].toString()));
        QVERIFY(dec.valid());
        const auto chunks = s[u"chunks"_s].toArray();
        const auto plain = s[u"plaintext"_s].toArray();
        for (int i = 0; i < chunks.size(); ++i) {
            const auto out = dec.pull(Crypto::unb64(chunks[i].toString()));
            QVERIFY(out);
            QCOMPARE(QString::fromUtf8(*out), plain[i].toString());
            QCOMPARE(dec.finished(), i == chunks.size() - 1);
        }

        // Round trip, and a flipped bit fails.
        Crypto::StreamEncryptor enc;
        const QByteArray a = enc.push("abc", false), b = enc.push("def", true);
        Crypto::StreamDecryptor dec2(Crypto::unb64(enc.fileKey()), Crypto::unb64(enc.header()));
        QCOMPARE(*dec2.pull(a), QByteArray("abc"));
        QByteArray bad = b;
        bad[0] = char(bad[0] ^ 1);
        QVERIFY(!dec2.pull(bad));
    }

    void sealedKey()
    {
        const auto k = v[u"sealedKey"_s].toObject();
        const Crypto::KeyPair keys{k[u"publicKey"_s].toString(), k[u"privateKey"_s].toString()};
        QCOMPARE(Crypto::b64(Crypto::openSealedKey(k[u"sealed"_s].toString(), keys)), k[u"newKey"_s].toString());
        const auto mine = Crypto::newKeyPair();
        const QByteArray K = Crypto::randomBytes(32);
        QCOMPARE(Crypto::openSealedKey(Crypto::sealKeyFor(K, mine.publicKey), mine), K);
        QVERIFY(Crypto::openSealedKey(Crypto::sealKeyFor(K, mine.publicKey), keys).isEmpty());
    }

    void pairingLink()
    {
        const auto parsed = Crypto::parsePairingLink(v[u"pairingLink"_s].toString());
        QVERIFY(parsed);
        QCOMPARE(parsed->origin, u"https://tidedrop.example.com"_s);
        QCOMPARE(Crypto::b64(parsed->K), v[u"groupKey"_s].toString());
        QCOMPARE(Crypto::pairingLink(parsed->origin, parsed->K), v[u"pairingLink"_s].toString());
        QVERIFY(!Crypto::parsePairingLink(u"https://example.com/#pair=short"_s));
        QVERIFY(!Crypto::parsePairingLink(u"not a link"_s));
    }

    void joinAnswer()
    {
        const auto j = v[u"joinAnswer"_s].toObject();
        const Crypto::KeyPair keys{j[u"publicKey"_s].toString(), j[u"privateKey"_s].toString()};
        QCOMPARE(Crypto::joinLink(u"https://tidedrop.example.com/"_s, keys.publicKey), j[u"link"_s].toString());
        const auto answer = Crypto::openJoinAnswer(j[u"sealed"_s].toString(), keys);
        QVERIFY(answer);
        QCOMPARE(Crypto::b64(answer->K), j[u"key"_s].toString());
        QCOMPARE(answer->pin, j[u"pin"_s].toString());
        QVERIFY(!Crypto::openJoinAnswer(j[u"sealed"_s].toString(), Crypto::newKeyPair()));
        QVERIFY(!Crypto::openJoinAnswer(u"short"_s, keys));
    }
};

QTEST_GUILESS_MAIN(CryptoTest)
#include "cryptotest.moc"
