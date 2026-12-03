// SPDX-License-Identifier: GPL-3.0-or-later
// tidedropd's place in Windows: a Start menu entry, "TideDrop" in Explorer's Send to menu,
// starting at sign-in, and showing received files in Explorer. There's no installer; tidedropd
// sets these up for wherever its .exe is each time it starts, and --uninstall removes them.
#pragma once

#include <QString>

namespace WinShell
{
void addShortcuts();
void setStartAtLogin(bool on);
void removeAll();
void showInFolder(const QString &path);
}
