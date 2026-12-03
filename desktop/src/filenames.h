// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QString>

namespace FileNames
{
// A received file's name, made safe to save in the download folder: only the name itself, never
// a path, nothing hidden, and (with windowsRules) nothing Windows refuses or treats as a device,
// such as "a:b", "name." or "CON.txt". Empty when nothing usable is left.
QString safe(const QString &raw, bool windowsRules);

constexpr bool WindowsRules =
#ifdef Q_OS_WIN
    true;
#else
    false;
#endif
}
