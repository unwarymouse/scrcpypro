#pragma once

#include "sp/Settings.h"

#include <QDialog>
#include <QString>

class QCheckBox;
class QFontComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSlider;
class QVBoxLayout;

namespace sp::ui {

class Fonts;

// Port of the Python launcher's SettingsDialog: UI FONT (family, size 8..24, preview line) and
// OUTPUT FONT (the same plus a colour swatch), DISPLAY (word wrap), plus PATHS & BEHAVIOR (adb / scrcpy path
// overrides, screenshot / record folders, restart adb on launch, minimize to tray).
//
// Every change is previewed live: the candidate is applied to `fonts` (if any) and emitted through
// previewChanged() (receivers should apply only the font/display fields). OK (accept) copies only
// the dialog's own fields into `live` (which emits its changed()) and saves it; Cancel, Escape and
// closing (reject) re-apply and emit the snapshot taken when the dialog opened. defaultOptions,
// windowGeometry, splitterState, forceWirelessAdb and uiFontColor are never touched, even if `live` changed
// them while the dialog was open.
class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    SettingsDialog(Settings* live, Fonts* fonts, QWidget* parent = nullptr);

    const Settings& candidate() const { return m_candidate; }

public slots:
    void accept() override;
    void reject() override;

signals:
    void previewChanged(const sp::Settings& candidate);

private:
    struct FontSection {
        QFontComboBox* family = nullptr;
        QSlider* size = nullptr;
        QLabel* sizeValue = nullptr;
        QPushButton* swatch = nullptr;   // the output font only
        QLabel* preview = nullptr;
    };

    QWidget* buildHeader();
    void buildFontSection(QVBoxLayout* col, const QString& title, bool ui, const QString& previewText);
    void buildDisplaySection(QVBoxLayout* col);
    void buildPathsSection(QVBoxLayout* col);
    QLineEdit* addPathRow(QVBoxLayout* col, const QString& label, const QString& objectName,
                          QString Settings::*field, const QString& placeholder, bool directory);
    void pickColor();   // the output font colour
    void resetToDefaults();
    void syncWidgets();      // candidate -> widgets, signals blocked
    void refreshPreviews();
    void preview();          // candidate -> fonts + previewChanged()
    void previewSettings(const Settings& s);   // fonts re-applied only when fontKey() changed
    static QString fontKey(const Settings& s);   // the font fields Fonts::apply reads

    Settings* m_live;
    Fonts* m_fonts;
    Settings m_candidate{QString()};   // never loaded or saved
    Settings m_original{QString()};
    QString m_appliedFontKey;

    FontSection m_ui, m_log;
    QCheckBox* m_wordWrap = nullptr;
    QLineEdit* m_adbPath = nullptr;
    QLineEdit* m_scrcpyPath = nullptr;
    QLineEdit* m_screenshotDir = nullptr;
    QLineEdit* m_recordDir = nullptr;
    QCheckBox* m_restartAdb = nullptr;
    QCheckBox* m_minimizeToTray = nullptr;
};

} // namespace sp::ui
