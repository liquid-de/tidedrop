// SPDX-License-Identifier: GPL-3.0-or-later
#include "secrets.h"

#include "settings.h"

#include <QObject>
#include <QTimer>

#ifdef Q_OS_WIN
#include <windows.h>
#include <wincred.h>

#include <string>
#else
#include <qt6keychain/keychain.h>
#endif

using namespace Qt::Literals::StringLiterals;

namespace
{
const auto Service = u"TideDrop"_s;

bool testKeystore()
{
    return qEnvironmentVariableIntValue("TIDEDROP_TEST_KEYSTORE") == 1;
}

ConfigGroup testSecrets()
{
    return openConfig(u"tidedrop-test-keys"_s, true)->group(u"Secrets"_s);
}

// Runs f on context's event loop, so results always arrive after the call returns.
void later(QObject *context, std::function<void()> f)
{
    QTimer::singleShot(0, context, std::move(f));
}

#ifdef Q_OS_WIN
// Generic credentials named "TideDrop/<key>", shown in Control Panel → Credential Manager →
// Windows Credentials. Only this Windows user can read them.
std::wstring target(const QString &key)
{
    return QString(Service + u'/' + key).toStdWString();
}

QString lastError()
{
    return qt_error_string(int(GetLastError()));
}
#endif
}

void Secrets::read(QObject *context, const QString &key, std::function<void(const QString &, const QString &)> done)
{
    if (testKeystore()) {
        const QString v = testSecrets().readEntry(key, QString());
        return later(context, [v, done] {
            done(v, v.isEmpty() ? u"notfound"_s : QString());
        });
    }
#ifdef Q_OS_WIN
    QString value, error;
    PCREDENTIALW cred = nullptr;
    if (CredReadW(target(key).c_str(), CRED_TYPE_GENERIC, 0, &cred)) {
        value = QString::fromUtf8(reinterpret_cast<const char *>(cred->CredentialBlob), qsizetype(cred->CredentialBlobSize));
        CredFree(cred);
    } else {
        error = GetLastError() == ERROR_NOT_FOUND ? u"notfound"_s : lastError();
    }
    later(context, [value, error, done] {
        done(value, error);
    });
#else
    auto *job = new QKeychain::ReadPasswordJob(Service, context);
    job->setKey(key);
    QObject::connect(job, &QKeychain::Job::finished, context, [job, done] {
        if (job->error() == QKeychain::EntryNotFound)
            return done({}, u"notfound"_s);
        done(job->textData(), job->error() ? job->errorString() : QString());
    });
    job->start();
#endif
}

void Secrets::write(QObject *context, const QString &key, const QString &value, std::function<void(const QString &)> done)
{
    if (testKeystore()) {
        auto g = testSecrets();
        g.writeEntry(key, value);
        g.sync();
        return later(context, [done] {
            done({});
        });
    }
#ifdef Q_OS_WIN
    std::wstring name = target(key);
    std::wstring user = Service.toStdWString();
    QByteArray blob = value.toUtf8();
    CREDENTIALW cred{};
    cred.Type = CRED_TYPE_GENERIC;
    cred.TargetName = name.data();
    cred.UserName = user.data();
    cred.CredentialBlobSize = DWORD(blob.size());
    cred.CredentialBlob = reinterpret_cast<LPBYTE>(blob.data());
    cred.Persist = CRED_PERSIST_LOCAL_MACHINE; // this user on this PC; never roams
    const QString error = CredWriteW(&cred, 0) ? QString() : lastError();
    later(context, [error, done] {
        done(error);
    });
#else
    auto *job = new QKeychain::WritePasswordJob(Service, context);
    job->setKey(key);
    job->setTextData(value);
    QObject::connect(job, &QKeychain::Job::finished, context, [job, done] {
        done(job->error() ? job->errorString() : QString());
    });
    job->start();
#endif
}

void Secrets::remove(QObject *context, const QString &key)
{
    if (testKeystore()) {
        auto g = testSecrets();
        g.deleteEntry(key);
        g.sync();
        return;
    }
#ifdef Q_OS_WIN
    Q_UNUSED(context);
    CredDeleteW(target(key).c_str(), CRED_TYPE_GENERIC, 0);
#else
    auto *job = new QKeychain::DeletePasswordJob(Service, context);
    job->setKey(key);
    job->start();
#endif
}
