// SPDX-License-Identifier: GPL-3.0-or-later
#include "filenames.h"

#include <QRegularExpression>

using namespace Qt::Literals::StringLiterals;

QString FileNames::safe(const QString &raw, bool windowsRules)
{
    QString name = raw;
    name.remove(QChar(0));
    // Whatever follows the last separator. Windows also takes backslashes as separators.
    name = name.section(u'/', -1);
    if (windowsRules) {
        name = name.section(u'\\', -1);
        for (QChar &c : name) {
            if (c.unicode() < 0x20 || u"<>:\"|?*"_s.contains(c))
                c = u'_';
        }
    }
    name = name.trimmed();
    while (name.startsWith(u'.'))
        name.remove(0, 1);
    if (windowsRules) {
        // Windows drops trailing dots and spaces, and some names are devices in any folder.
        while (name.endsWith(u'.') || name.endsWith(u' '))
            name.chop(1);
        static const QRegularExpression device(u"^(CON|PRN|AUX|NUL|COM[0-9¹²³]|LPT[0-9¹²³])(\\..*)?$"_s,
                                               QRegularExpression::CaseInsensitiveOption);
        if (device.match(name).hasMatch())
            name.prepend(u'_');
    }
    return name;
}
