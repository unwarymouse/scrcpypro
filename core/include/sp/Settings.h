#pragma once

#include "sp/SessionOptions.h"

#include <QByteArray>
#include <QJsonObject>
#include <QObject>
#include <QString>

namespace sp {

// Global app settings, persisted as camelCase JSON. applyJson() also reads the snake_case keys of
// the previous Python launcher's scrcpy_gui_settings.json (ui_font_family, window_geometry, ...).
class Settings : public QObject {
    Q_OBJECT
public:
    explicit Settings(QString filePath, QObject* parent = nullptr);

    static QString defaultDir();           // <config dir>/scrcpy_pro (QStandardPaths)
    // <exe dir>/scrcpy_gui_settings.json if it exists, else {}. A test override replaces the lookup entirely.
    static QString legacySettingsPath();
    static void setLegacyPathForTests(const QString& path);   // empty = disabled

    QString filePath() const { return m_path; }
    bool load();                 // missing file -> current values kept, true; malformed -> false, untouched
    bool save() const;           // atomic (QSaveFile); creates the directory if missing

    SessionOptions defaultOptions;        // sidebar state persists here
    QString uiFontFamily = "Consolas"; int uiFontSize = 9; QString uiFontColor = "#ffffff";
    QString logFontFamily = "Consolas"; int logFontSize = 9; QString logFontColor = "#39ff8f"; bool wordWrap = true;
    bool forceWirelessAdb = true, restartAdbOnLaunch = true, minimizeToTray = true;
    QString adbPathOverride, scrcpyPathOverride, screenshotDir, recordDir;
    bool showStats = false;                      // the session tabs' stats overlay
    bool dualPane = false;                       // Layout: two phones side by side in one tab
    QString dualLeftId, dualRightId;             // that tab's phones (device ids); kept in single pane mode
    QByteArray windowGeometry, splitterState;   // base64 in JSON

    QJsonObject toJson() const;
    void applyJson(const QJsonObject& o);   // unknown keys ignored, wrong types keep current values; emits changed()

signals:
    void changed();

private:
    QString m_path;
};

} // namespace sp
