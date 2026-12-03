// SPDX-License-Identifier: GPL-3.0-or-later
#include "qr.h"

#if TIDEDROP_KDE
#include <Prison/Barcode>
#else
#include <QPainter>

#include <qrencode.h>

#include <memory>
#endif

QImage qrCode(const QString &text, int size)
{
#if TIDEDROP_KDE
    auto qr = Prison::Barcode::create(Prison::QRCode);
    if (!qr)
        return {};
    qr->setData(text);
    return qr->toImage(QSizeF(size, size));
#else
    const QByteArray utf8 = text.toUtf8();
    const std::unique_ptr<QRcode, decltype(&QRcode_free)> code(QRcode_encodeString(utf8.constData(), 0, QR_ECLEVEL_M, QR_MODE_8, 1),
                                                                &QRcode_free);
    if (!code)
        return {};
    // Whole pixels per module, so the code stays sharp; 4 modules of quiet zone on every side.
    const int modules = code->width + 8;
    const int scale = std::max(1, size / modules);
    QImage img(modules * scale, modules * scale, QImage::Format_RGB32);
    img.fill(Qt::white);
    QPainter p(&img);
    for (int y = 0; y < code->width; ++y) {
        for (int x = 0; x < code->width; ++x) {
            if (code->data[y * code->width + x] & 1)
                p.fillRect((x + 4) * scale, (y + 4) * scale, scale, scale, Qt::black);
        }
    }
    return img;
#endif
}
