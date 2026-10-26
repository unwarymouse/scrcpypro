#pragma once

#include "sp/DeviceRecord.h"
#include "sp/SessionOptions.h"

#include <QDialog>

class QCheckBox;
class QLineEdit;

namespace sp::ui {

class Fonts;
class OptionsPanel;

// The device menu's "Options override…": one remembered device's Nickname, "Auto-connect on
// startup", "Auto-mirror on startup" and "Use custom options for this device", which enables an
// embedded OptionsPanel. The panel starts from record.optionsOverride over `globalDefaults` (the
// sidebar's options), so it shows what the device gets today; custom starts ticked iff the record
// has an override. Header with Cancel and OK, like SettingsDialog.
//
// The dialog edits a copy: nothing is applied anywhere. The caller reads result() once it is
// accepted (Cancel, Escape and closing just reject). `fonts` may be null and must otherwise
// outlive the dialog.
class DeviceOptionsDialog : public QDialog {
    Q_OBJECT
public:
    DeviceOptionsDialog(DeviceRecord record, const SessionOptions& globalDefaults, Fonts* fonts,
                        QWidget* parent = nullptr);

    // The record with the dialog's fields: nickname (trimmed; empty = the model name), autoConnect,
    // autoMirror, and optionsOverride = the panel's full SessionOptions json when custom is on,
    // else an empty object. Every other field is the record as passed in.
    DeviceRecord result() const;

private:
    QWidget* buildHeader();

    DeviceRecord m_record;
    QLineEdit* m_nickname = nullptr;
    QCheckBox* m_autoConnect = nullptr;
    QCheckBox* m_autoMirror = nullptr;
    QCheckBox* m_custom = nullptr;
    OptionsPanel* m_panel = nullptr;
};

} // namespace sp::ui
