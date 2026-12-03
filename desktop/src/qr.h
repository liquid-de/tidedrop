// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QImage>
#include <QString>

// text as a QR code, black on white with a quiet zone, about size × size pixels. Null if it
// doesn't fit in one.
QImage qrCode(const QString &text, int size);
