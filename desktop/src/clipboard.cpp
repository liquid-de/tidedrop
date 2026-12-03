// SPDX-License-Identifier: GPL-3.0-or-later
#include "clipboard.h"

#include <QGuiApplication>
#include <QMimeData>

using namespace Qt::Literals::StringLiterals;

namespace
{
const auto KdeHint = u"x-kde-passwordManagerHint"_s;

#ifdef Q_OS_WIN
// How Qt names a Windows clipboard format that has no MIME type of its own.
QString windowsFormat(const char *name)
{
    return u"application/x-qt-windows-mime;value=\"%1\""_s.arg(QLatin1StringView(name));
}

// A DWORD that is 0. Missing or any other value: allowed.
bool isZeroDword(const QMimeData *mime, const QString &format)
{
    if (!mime->hasFormat(format))
        return false;
    const QByteArray v = mime->data(format);
    return v.size() >= 4 && v.startsWith(QByteArray(4, '\0'));
}
#endif
}

SystemClipboard *Clipboard::system()
{
#if TIDEDROP_KDE
    return KSystemClipboard::instance();
#else
    return QGuiApplication::clipboard();
#endif
}

bool Clipboard::isSecret(const QMimeData *mime)
{
    if (mime->data(KdeHint) == "secret")
        return true;
#ifdef Q_OS_WIN
    if (mime->hasFormat(windowsFormat("ExcludeClipboardContentFromMonitorProcessing")))
        return true;
    if (isZeroDword(mime, windowsFormat("CanIncludeInClipboardHistory")) || isZeroDword(mime, windowsFormat("CanUploadToCloudClipboard")))
        return true;
#endif
    return false;
}

void Clipboard::markSecret(QMimeData *mime)
{
    mime->setData(KdeHint, "secret");
#ifdef Q_OS_WIN
    // Also keeps it out of Windows' clipboard history and cloud clipboard.
    mime->setData(windowsFormat("ExcludeClipboardContentFromMonitorProcessing"), QByteArray(4, '\0'));
    mime->setData(windowsFormat("CanIncludeInClipboardHistory"), QByteArray(4, '\0'));
    mime->setData(windowsFormat("CanUploadToCloudClipboard"), QByteArray(4, '\0'));
#endif
}
