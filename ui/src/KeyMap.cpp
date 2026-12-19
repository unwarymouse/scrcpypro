#include "sp/ui/KeyMap.h"

#include "sp/protocol/Constants.h"

#include <optional>

namespace sp::ui {

using namespace sp::proto;

namespace {

// AKEYCODE_STAR / AKEYCODE_POUND (not needed anywhere else, so not in Constants.h).
constexpr qint32 kAkeyStar = 17, kAkeyPound = 18;

// Keys that are always injected as key events (RENDER §3.4 table).
std::optional<qint32> specialKey(int key)
{
    switch (key) {
    case Qt::Key_Return: return akey::Enter;
    case Qt::Key_Enter: return akey::NumpadEnter;
    case Qt::Key_Escape: return akey::Escape;
    case Qt::Key_Backspace: return akey::Del;
    case Qt::Key_Delete: return akey::ForwardDel;
    case Qt::Key_Tab:
    case Qt::Key_Backtab: return akey::Tab;   // Shift+Tab: Qt reports Backtab, Shift is in the meta state
    case Qt::Key_Home: return akey::MoveHome;
    case Qt::Key_End: return akey::MoveEnd;
    case Qt::Key_PageUp: return akey::PageUp;
    case Qt::Key_PageDown: return akey::PageDown;
    case Qt::Key_Insert: return akey::Insert;
    case Qt::Key_Left: return akey::DpadLeft;
    case Qt::Key_Up: return akey::DpadUp;
    case Qt::Key_Right: return akey::DpadRight;
    case Qt::Key_Down: return akey::DpadDown;
    case Qt::Key_Shift: return akey::ShiftLeft;
    case Qt::Key_Control: return akey::CtrlLeft;
    case Qt::Key_Alt: return akey::AltLeft;
    case Qt::Key_Meta: return akey::MetaLeft;
    case Qt::Key_Menu: return akey::Menu;
    default: return std::nullopt;
    }
}

// Digits and punctuation: raw only as part of a Ctrl/Meta chord, otherwise typed as text.
std::optional<qint32> chordSymbolKey(int key)
{
    if (key >= Qt::Key_0 && key <= Qt::Key_9)
        return akey::Digit0 + (key - Qt::Key_0);
    switch (key) {
    case Qt::Key_Comma: return akey::Comma;
    case Qt::Key_Period: return akey::Period;
    case Qt::Key_Minus: return akey::Minus;
    case Qt::Key_Equal: return akey::Equals;
    case Qt::Key_BracketLeft: return akey::LeftBracket;
    case Qt::Key_BracketRight: return akey::RightBracket;
    case Qt::Key_Backslash: return akey::Backslash;
    case Qt::Key_Semicolon: return akey::Semicolon;
    case Qt::Key_Apostrophe: return akey::Apostrophe;
    case Qt::Key_Slash: return akey::Slash;
    case Qt::Key_At: return akey::At;
    case Qt::Key_Plus: return akey::Plus;
    case Qt::Key_QuoteLeft: return akey::Grave;
    case Qt::Key_NumberSign: return kAkeyPound;
    case Qt::Key_Asterisk: return kAkeyStar;
    default: return std::nullopt;
    }
}

} // namespace

KeyMapping mapKey(int qtKey, Qt::KeyboardModifiers mods, const QString& text)
{
    if (const auto code = specialKey(qtKey))
        return {*code, false};

    const bool printable = !text.isEmpty() && text.at(0).isPrint();
    // Windows AltGr arrives as Ctrl+Alt; with printable text it is a character, not a chord.
    const bool altGr = mods.testFlag(Qt::ControlModifier) && mods.testFlag(Qt::AltModifier) && printable;
    if (altGr)
        return {0, true};

    // Dead key, then a letter: the key is the letter's, only the text has the accent.
    if (qtKey >= Qt::Key_A && qtKey <= Qt::Key_Z && printable && text.at(0).unicode() > 0x7F
        && !(mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))
        && text.normalized(QString::NormalizationForm_D).at(0).toUpper().unicode() == qtKey)
        return {0, true};
    if (qtKey >= Qt::Key_A && qtKey <= Qt::Key_Z)   // letters stay raw so WASD works in games
        return {akey::A + (qtKey - Qt::Key_A), false};
    if (qtKey == Qt::Key_Space)
        return {akey::Space, false};

    if (mods & (Qt::ControlModifier | Qt::MetaModifier)) {
        if (const auto code = chordSymbolKey(qtKey))
            return {*code, false};
        return {};
    }
    if (printable)
        return {0, true};
    return {};
}

qint32 metaState(Qt::KeyboardModifiers mods, bool capsLock)
{
    qint32 m = capsLock ? ameta::CapsLockOn : 0;
    if (mods & Qt::ShiftModifier)
        m |= ameta::ShiftOn | ameta::ShiftLeftOn;
    if (mods & Qt::ControlModifier)
        m |= ameta::CtrlOn | ameta::CtrlLeftOn;
    if (mods & Qt::AltModifier)
        m |= ameta::AltOn | ameta::AltLeftOn;
    if (mods & Qt::MetaModifier)
        m |= ameta::MetaOn | ameta::MetaLeftOn;
    return m;
}

} // namespace sp::ui
