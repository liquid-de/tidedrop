// SPDX-License-Identifier: GPL-3.0-or-later
// The system clipboard (KSystemClipboard in the KDE build, which also works on Wayland without
// focus, or wl-clipboard where the compositor doesn't let it; QClipboard otherwise) and the
// marks password managers put on what they copy.
#pragma once

#if TIDEDROP_KDE
#include <KSystemClipboard>
using SystemClipboard = KSystemClipboard;
#else
#include <QClipboard>
using SystemClipboard = QClipboard;
#endif

class QMimeData;

namespace Clipboard
{
SystemClipboard *system();

// Marked as secret by a password manager: KDE's x-kde-passwordManagerHint, or on Windows
// ExcludeClipboardContentFromMonitorProcessing, or CanIncludeInClipboardHistory or
// CanUploadToCloudClipboard set to 0 (1Password, Bitwarden, KeePass and others use these).
bool isSecret(const QMimeData *mime);

// Marks data that should stay on this computer the same ways.
void markSecret(QMimeData *mime);
}
