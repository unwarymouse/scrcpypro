#pragma once

#include "sp/SessionOptions.h"

#include <QString>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QSlider;
class QVBoxLayout;

namespace sp::ui {

class Fonts;

// The mirroring-option controls of the sidebar, also embedded in DeviceOptionsDialog: the SCRCPY
// OPTIONS, WINDOW & INPUT and CAPTURE & RELIABILITY sections (a muted heading each, dividers
// between them), one column with no margins.
//
// Bound both ways to SessionOptions: setOptions() fills the controls without emitting, options()
// reads them, and any user change emits optionsChanged(). Fields without a control (recordPath)
// keep the value last passed to setOptions(). Every control keeps the object name the sidebar
// always had ("stayAwake", "bitrateSlider", "maxSizeCombo", ...). `fonts` may be null and must
// otherwise outlive the panel.
class OptionsPanel : public QWidget {
    Q_OBJECT
public:
    explicit OptionsPanel(Fonts* fonts, QWidget* parent = nullptr);

    SessionOptions options() const;
    void setOptions(const SessionOptions& options);

    // Adds a caller-owned control at the end of SCRCPY OPTIONS' check boxes, before Bitrate (the
    // sidebar's Force Wireless ADB, which is not a SessionOptions field). It does not report
    // through optionsChanged(); the panel reparents it.
    void addScrcpyOptionWidget(QWidget* widget);
    // The same at the top of SCRCPY OPTIONS, above Stay Awake (the sidebar's Layout button).
    void addScrcpyTopWidget(QWidget* widget);

signals:
    void optionsChanged(const sp::SessionOptions& options);

private:
    void build();
    QCheckBox* addCheck(const QString& objectName, const QString& text);
    void addFieldRow(const QString& label, QWidget* field);
    void emitOptionsChanged();

    Fonts* m_fonts = nullptr;
    QVBoxLayout* m_col = nullptr;
    int m_scrcpyTopIndex = 0;     // layout index for addScrcpyTopWidget()
    int m_scrcpyExtraIndex = 0;   // layout index for addScrcpyOptionWidget()
    SessionOptions m_base;        // fields without a control
    bool m_updating = false;      // setOptions() in progress: no optionsChanged()

    QCheckBox* m_stayAwake = nullptr;
    QCheckBox* m_showTouches = nullptr;
    QCheckBox* m_turnScreenOff = nullptr;
    QCheckBox* m_clipboardAutosync = nullptr;
    QCheckBox* m_powerOffOnClose = nullptr;
    QComboBox* m_codec = nullptr;
    QSlider* m_bitrate = nullptr;
    QLabel* m_bitrateValue = nullptr;
    QComboBox* m_maxSize = nullptr;

    QCheckBox* m_fullscreen = nullptr;
    QCheckBox* m_alwaysOnTop = nullptr;
    QCheckBox* m_borderless = nullptr;
    QCheckBox* m_viewOnly = nullptr;
    QCheckBox* m_audio = nullptr;
    QCheckBox* m_hwDecode = nullptr;
    QCheckBox* m_uhidKeyboard = nullptr;
    QLineEdit* m_maxFps = nullptr;
    QComboBox* m_orientation = nullptr;
    QLineEdit* m_crop = nullptr;

    QCheckBox* m_recordEnabled = nullptr;
    QCheckBox* m_autoReconnect = nullptr;
};

} // namespace sp::ui
