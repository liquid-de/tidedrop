// SPDX-License-Identifier: GPL-3.0-or-later
#include "icons.h"

#include <QPainter>
#include <QPainterPath>
#include <QSvgRenderer>

using namespace Qt::Literals::StringLiterals;

namespace
{
QIcon render(bool active)
{
    QSvgRenderer svg(u":/icons/tidedrop.svg"_s);
    QIcon icon;
    for (int size : {16, 20, 24, 32, 40, 48, 64, 128, 256}) {
        QImage img(size, size, QImage::Format_ARGB32_Premultiplied);
        img.fill(Qt::transparent);
        {
            QPainter p(&img);
            p.setRenderHint(QPainter::Antialiasing);
            // Rounded corners, like other icons in the Windows tray and taskbar.
            QPainterPath clip;
            clip.addRoundedRect(QRectF(0, 0, size, size), size * 0.2, size * 0.2);
            p.setClipPath(clip);
            svg.render(&p, QRectF(0, 0, size, size));
        }
        if (!active) {
            img = img.convertToFormat(QImage::Format_ARGB32);
            for (int y = 0; y < size; ++y) {
                auto *line = reinterpret_cast<QRgb *>(img.scanLine(y));
                for (int x = 0; x < size; ++x) {
                    const int g = qGray(line[x]);
                    line[x] = qRgba(g, g, g, qAlpha(line[x]) * 3 / 5);
                }
            }
        }
        icon.addPixmap(QPixmap::fromImage(img));
    }
    return icon;
}
}

QIcon Icons::app(bool active)
{
    static const QIcon on = render(true), off = render(false);
    return active ? on : off;
}
