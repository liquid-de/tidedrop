// SPDX-License-Identifier: GPL-3.0-or-later
// Where the group key and this device's private key live: the user's wallet through QtKeychain
// (KWallet or the Secret Service) on Linux, the Credential Manager on Windows.
//
// TIDEDROP_TEST_KEYSTORE=1 is only for automated tests: the secrets then go into a plain file in
// the config folder and the wallet is never contacted (it would be the user's real one, even in
// a separate D-Bus session).
#pragma once

#include <QString>

#include <functional>

class QObject;

namespace Secrets
{
// done(value, error) runs later, on context's thread; error is "notfound" when there is no such
// entry.
void read(QObject *context, const QString &key, std::function<void(const QString &value, const QString &error)> done);
void write(QObject *context, const QString &key, const QString &value, std::function<void(const QString &error)> done);
void remove(QObject *context, const QString &key);
}
