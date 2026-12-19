#include "sp/ui/Theme.h"

#include <QHash>
#include <QSize>

#include <utility>

// The icons live in a static library's qrc; an unreferenced resource object would be dropped by
// the linker, so register it explicitly. Q_INIT_RESOURCE must be used outside any namespace.
static void initThemeResources()
{
    Q_INIT_RESOURCE(ui);
}

namespace sp::ui::theme {

const char* const kBgBase = "#0e1117";
const char* const kBgPanel = "#161b22";
const char* const kBgInput = "#1c2128";
const char* const kBgLog = "#0d1117";
const char* const kAccent = "#2ea043";
const char* const kAccentDim = "#1a4a28";
const char* const kMuted = "#484f58";
const char* const kTextPri = "#e6edf3";
const char* const kTextSec = "#8b949e";
const char* const kTextLog = "#7ee787";
const char* const kWarn = "#f78166";
const char* const kBorder = "#30363d";
const char* const kSelected = "#1e3a24";

namespace {

// build_stylesheet() of scrcpy_gui_qt.pyw, verbatim; @NAME@ is substituted with the palette.
const char* const kQss = R"QSS(
    QWidget { background: @BG_BASE@; color: @TEXT_PRI@; }
    QLabel { background: transparent; }
    QFrame#panel    { background: @BG_PANEL@; border: 1px solid @BORDER@; }
    QFrame#header   { background: @BG_PANEL@; border: 1px solid @BORDER@; }
    QFrame#statusbar{ background: @BG_PANEL@; border: 1px solid @BORDER@; }
    QFrame#logpanel { background: @BG_LOG@;   border: 1px solid @BORDER@; }
    QFrame#loghdr   { background: @BG_PANEL@; }
    QFrame#card     { background: @BG_INPUT@; border: 1px solid @BORDER@; border-radius: 6px; }
    QFrame#divider  { background: @BORDER@; border: 0; }
    QScrollArea     { border: 0; background: transparent; }
    QScrollArea > QWidget > QWidget { background: transparent; }

    QLineEdit {
        background: @BG_INPUT@; border: 1px solid @BORDER@; border-radius: 6px;
        color: @TEXT_PRI@; padding: 4px 6px;
    }
    QLineEdit:focus { border: 1px solid @ACCENT@; }

    QCheckBox { background: transparent; color: @TEXT_PRI@; spacing: 6px; }
    QCheckBox::indicator {
        width: 15px; height: 15px; border: 1px solid @MUTED@;
        border-radius: 4px; background: @BG_INPUT@;
    }
    QCheckBox::indicator:checked { background: @ACCENT@; border: 1px solid @ACCENT@; }

    QPushButton {
        background: @BG_INPUT@; border: 1px solid @BORDER@; border-radius: 6px;
        color: @TEXT_PRI@; padding: 6px 10px;
    }
    QPushButton:hover    { background: @BORDER@; }
    QPushButton:disabled { color: @MUTED@; border-color: @BORDER@; }
    QPushButton#primary {
        background: @ACCENT_DIM@; border: 1px solid @ACCENT@;
        color: @TEXT_PRI@; font-weight: bold;
    }
    QPushButton#primary:hover    { background: @ACCENT@; }
    QPushButton#primary:disabled { background: @BG_PANEL@; border-color: @BORDER@; color: @MUTED@; }
    QPushButton#ghost { background: transparent; border: 0; color: @MUTED@; }
    QPushButton#ghost:hover { background: @BORDER@; color: @TEXT_PRI@; }
    QPushButton#danger { background: transparent; border: 0; color: @MUTED@; }
    QPushButton#danger:hover { background: @WARN@; color: #ffffff; }

    QComboBox, QFontComboBox {
        background: @BG_INPUT@; border: 1px solid @BORDER@; border-radius: 6px;
        color: @TEXT_PRI@; padding: 4px 8px;
    }
    QComboBox::drop-down, QFontComboBox::drop-down { border: 0; width: 18px; }
    QComboBox QAbstractItemView {
        background: @BG_PANEL@; color: @TEXT_PRI@;
        selection-background-color: @ACCENT_DIM@; border: 1px solid @BORDER@;
        outline: 0;
    }

    QSlider::groove:horizontal { height: 4px; background: @BORDER@; border-radius: 2px; }
    QSlider::sub-page:horizontal { background: @ACCENT_DIM@; border-radius: 2px; }
    QSlider::handle:horizontal {
        width: 14px; height: 14px; margin: -6px 0; border-radius: 7px; background: @ACCENT@;
    }

    QTextEdit { background: @BG_LOG@; border: 0; }

    QScrollBar:vertical   { background: transparent; width: 10px; margin: 0; }
    QScrollBar::handle:vertical   { background: @BORDER@; border-radius: 5px; min-height: 24px; }
    QScrollBar::handle:vertical:hover { background: @MUTED@; }
    QScrollBar:horizontal { background: transparent; height: 10px; margin: 0; }
    QScrollBar::handle:horizontal { background: @BORDER@; border-radius: 5px; min-width: 24px; }
    QScrollBar::handle:horizontal:hover { background: @MUTED@; }
    QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
    QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }

    QMenu { background: @BG_PANEL@; color: @TEXT_PRI@; border: 1px solid @BORDER@; }
    QMenu::item { padding: 5px 22px; }
    QMenu::item:selected { background: @ACCENT_DIM@; }
    QMenu::item:disabled { color: @MUTED@; }
    QMenu::separator { height: 1px; background: @BORDER@; margin: 4px 8px; }

    QToolTip { background: @BG_PANEL@; color: @TEXT_PRI@; border: 1px solid @BORDER@; }

    /* Not in the launcher (it had no tabs): without these the native Windows style draws light
       tabs under the pale text above, and the tab titles are unreadable. */
    QTabWidget::pane { border: 0; }
    QRadioButton { background: transparent; color: @TEXT_PRI@; spacing: 6px; }
    QRadioButton:disabled { color: @MUTED@; }
    QRadioButton::indicator {
        width: 13px; height: 13px; border: 1px solid @MUTED@; border-radius: 7px; background: @BG_INPUT@;
    }
    QRadioButton::indicator:checked { background: @ACCENT@; border: 1px solid @ACCENT@; }
    QComboBox:disabled { color: @MUTED@; }
    QTabBar::tab {
        background: @BG_PANEL@; color: @TEXT_SEC@; border: 1px solid @BORDER@; border-bottom: 0;
        border-top-left-radius: 6px; border-top-right-radius: 6px; padding: 6px 12px; margin-right: 2px;
    }
    QTabBar::tab:selected { background: @BG_INPUT@; color: @TEXT_PRI@; border-color: @ACCENT@; }
    QTabBar::tab:hover:!selected { color: @TEXT_PRI@; }
    )QSS";

} // namespace

QString stylesheet()
{
    // The @...@ delimiters keep ACCENT and ACCENT_DIM apart, so the order does not matter.
    static const std::pair<const char*, const char*> kVars[] = {
        {"@BG_BASE@", kBgBase},   {"@BG_PANEL@", kBgPanel}, {"@BG_INPUT@", kBgInput},
        {"@BG_LOG@", kBgLog},     {"@ACCENT@", kAccent},    {"@ACCENT_DIM@", kAccentDim},
        {"@MUTED@", kMuted},      {"@TEXT_PRI@", kTextPri}, {"@TEXT_SEC@", kTextSec},
        {"@WARN@", kWarn},        {"@BORDER@", kBorder},    {"@SELECTED@", kSelected},
    };
    QString qss = QString::fromLatin1(kQss);
    for (const auto& [name, value] : kVars)
        qss.replace(QLatin1String(name), QLatin1String(value));
    return qss;
}

QColor tagColor(const QString& tag)
{
    static const QHash<QString, QString> kTagColors = {
        {"ts", kMuted},
        {"cmd", kAccent},
        {"error", kWarn},
        {"warn", "#f0c040"},
        {"success", "#4ade80"},
        {"exit_ok", "#4ade80"},
        {"exit_err", kWarn},
        {"info", "#60a5fa"},
        {"ping_ok", "#4ade80"},
        {"ping_fail", "#f0c040"},
        {"devinfo", "#60a5fa"},
    };
    const auto it = kTagColors.constFind(tag);
    return it == kTagColors.cend() ? QColor() : QColor(*it);
}

QStringList sessionColors()
{
    return {"#38bdf8", "#fb923c", "#a78bfa", "#f472b6", "#34d399", "#fbbf24"};
}

QString contrastColor(const QString& hex)
{
    QString h = hex;
    while (h.startsWith(QLatin1Char('#')))   // Python's lstrip("#")
        h.remove(0, 1);
    int rgb[3];
    for (int i = 0; i < 3; ++i) {
        const QString part = h.mid(i * 2, 2);
        bool ok = false;
        rgb[i] = part.toInt(&ok, 16);
        if (part.isEmpty() || !ok)
            return QStringLiteral("#ffffff");
    }
    return (0.299 * rgb[0] + 0.587 * rgb[1] + 0.114 * rgb[2]) > 128 ? QStringLiteral("#000000")
                                                                    : QStringLiteral("#ffffff");
}

QIcon appIcon()
{
    // Rendered by tools/make_icon.py; 16 and 24 px are a simplified drawing, not a downscale.
    initThemeResources();
    QIcon icon;
    for (int size : {16, 24, 32, 48, 64, 128, 256})
        icon.addFile(QStringLiteral(":/sp/icons/scrcpy_pro_%1.png").arg(size), QSize(size, size));
    return icon;
}

} // namespace sp::ui::theme
