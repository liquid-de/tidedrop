// SPDX-License-Identifier: GPL-3.0-or-later
// i18n(), i18nc() and i18np(): KI18n in the KDE build. Without KDE, the same calls fill in %1, %2…
// and nothing is translated yet.
#pragma once

#if TIDEDROP_KDE
#include <KLocalizedString>
#else
#include <QString>
#include <QStringList>

#include <type_traits>

namespace L10n
{
template<typename T>
QString toArg(const T &v)
{
    if constexpr (std::is_arithmetic_v<T>)
        return QString::number(v);
    else
        return QString(v);
}

// Replaces %1…%9; a placeholder without an argument stays as it is.
inline QString fill(const char *text, const QStringList &args)
{
    const QString in = QString::fromUtf8(text);
    QString out;
    out.reserve(in.size());
    for (qsizetype i = 0; i < in.size(); ++i) {
        if (in[i] == u'%' && i + 1 < in.size() && in[i + 1] >= u'1' && in[i + 1] <= u'9') {
            const int n = in[i + 1].unicode() - u'1';
            if (n < args.size()) {
                out += args[n];
                ++i;
                continue;
            }
        }
        out += in[i];
    }
    return out;
}
}

template<typename... A>
QString i18n(const char *text, const A &...args)
{
    return L10n::fill(text, {L10n::toArg(args)...});
}

template<typename... A>
QString i18nc(const char * /*context*/, const char *text, const A &...args)
{
    return L10n::fill(text, {L10n::toArg(args)...});
}

template<typename N, typename... A>
QString i18np(const char *singular, const char *plural, N n, const A &...args)
{
    return L10n::fill(n == 1 ? singular : plural, {L10n::toArg(n), L10n::toArg(args)...});
}
#endif
