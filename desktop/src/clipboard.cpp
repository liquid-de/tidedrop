// SPDX-License-Identifier: GPL-3.0-or-later
#include "clipboard.h"

#include <QGuiApplication>
#include <QMimeData>

#if TIDEDROP_KDE
#include "wlclipboard.h"

#include <QLoggingCategory>

#include <wayland-client.h>

#include <cstring>
#endif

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

#if TIDEDROP_KDE
Q_LOGGING_CATEGORY(lcClipboard, "tidedrop.clipboard")

// The compositor lets clients without focus see the clipboard (ext- or wlr-data-control), as
// KSystemClipboard needs. Asked on a connection of our own, so Qt's isn't disturbed.
bool hasDataControl()
{
    wl_display *display = wl_display_connect(nullptr);
    if (!display)
        return false;
    bool found = false;
    static const wl_registry_listener listener{
        .global =
            [](void *data, wl_registry *, uint32_t, const char *interface, uint32_t) {
                if (!std::strcmp(interface, "ext_data_control_manager_v1") || !std::strcmp(interface, "zwlr_data_control_manager_v1"))
                    *static_cast<bool *>(data) = true;
            },
        .global_remove = [](void *, wl_registry *, uint32_t) {},
    };
    wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &listener, &found);
    wl_display_roundtrip(display);
    wl_registry_destroy(registry);
    wl_display_disconnect(display);
    return found;
}

// KSystemClipboard, unless it can't see the clipboard from the background (on Wayland without
// data-control) and wl-clipboard can. TIDEDROP_CLIPBOARD=wl-clipboard or kde picks one.
SystemClipboard *choose()
{
    const QString forced = qEnvironmentVariable("TIDEDROP_CLIPBOARD");
    bool wl = false;
    if (forced == u"wl-clipboard"_s)
        wl = true;
    else if (forced.isEmpty())
        wl = QGuiApplication::platformName() == u"wayland"_s && !hasDataControl() && WlClipboard::available();
    if (!wl)
        return KSystemClipboard::instance();
    qCInfo(lcClipboard) << "using wl-clipboard for the clipboard";
    return new WlClipboard(qApp);
}
#endif
}

SystemClipboard *Clipboard::system()
{
#if TIDEDROP_KDE
    static SystemClipboard *const clipboard = choose();
    return clipboard;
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
