#pragma once

#include <QColor>
#include <QIcon>
#include <QString>
#include <QStringList>

// The GitHub-dark look of the retired Python launcher (scrcpy_gui_qt.pyw), ported verbatim.
namespace sp::ui::theme {

// Colour palette (change here to retheme).
extern const char* const kBgBase;      // "#0e1117"
extern const char* const kBgPanel;     // "#161b22"
extern const char* const kBgInput;     // "#1c2128"
extern const char* const kBgLog;       // "#0d1117"
extern const char* const kAccent;      // "#2ea043"
extern const char* const kAccentDim;   // "#1a4a28"
extern const char* const kMuted;       // "#484f58"
extern const char* const kTextPri;     // "#e6edf3"
extern const char* const kTextSec;     // "#8b949e"
extern const char* const kTextLog;     // "#7ee787"
extern const char* const kWarn;        // "#f78166"
extern const char* const kBorder;      // "#30363d"
extern const char* const kSelected;    // "#1e3a24"

// Application-wide QSS (object names: panel, header, statusbar, logpanel, loghdr, card, divider,
// and the QPushButton variants primary, ghost, danger).
QString stylesheet();

// Log-tag colour ("ts", "cmd", "error", "warn", "success", "exit_ok", "exit_err", "info",
// "ping_ok", "ping_fail", "devinfo"); an invalid QColor for any other tag.
QColor tagColor(const QString& tag);

// Per-session label colours, cycled as devices connect.
QStringList sessionColors();

// "#000000" or "#ffffff", whichever contrasts better with hex ("#rrggbb", '#' optional);
// "#ffffff" for anything unparsable.
QString contrastColor(const QString& hex);

// The app icon (a phone on a green tile) in 16 to 256 px, for the windows and the tray.
QIcon appIcon();

} // namespace sp::ui::theme
