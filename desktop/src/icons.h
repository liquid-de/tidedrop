// SPDX-License-Identifier: GPL-3.0-or-later
// TideDrop's own icon for builds without an icon theme (Windows), from the SVG built into the
// program. Inactive is the same icon faded to grey, for the tray while offline or paused.
#pragma once

#include <QIcon>

namespace Icons
{
QIcon app(bool active = true);
}
