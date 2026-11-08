#pragma once

#include <functional>

namespace windeco
{
/**
 * Follows the desktop's light/dark preference:
 *
 *  1. org.freedesktop.appearance color-scheme from the XDG settings portal
 *     (what GTK4/libadwaita and Qt apps follow), if it says dark or light;
 *  2. otherwise the GTK theme name (Xfce xsettings, else gtk-3.0/settings.ini):
 *     a name containing "dark" means dark.
 *
 * D-Bus runs on a private thread; @on_change is called on the compositor's
 * event loop whenever the result changes.
 */
void darkmode_start(std::function<void(bool dark)> on_change);
void darkmode_stop();

/** The current result (light until something is known). */
bool darkmode_is_dark();
}
