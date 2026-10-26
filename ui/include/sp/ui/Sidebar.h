#pragma once

#include "sp/SessionOptions.h"
#include "sp/ui/DeviceRow.h"

#include <QFrame>
#include <QList>
#include <QString>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QMenu;
class QPushButton;
class QSlider;
class QVBoxLayout;

namespace sp::ui {

class Fonts;

// The left column of the main window (_build_sidebar of the Python launcher, fixed width 300):
// Detect (F5) above a scroll area holding DEVICES (a card of DeviceRow), Screenshot, MANUAL
// CONNECTION (ip, port, "Pair new device…" -> pairRequested()), SCRCPY OPTIONS, WINDOW & INPUT,
// CAPTURE & RELIABILITY, "Open in external scrcpy window" and Connect (F6, primary; enabled once a
// row is selected or an IP is typed).
//
// The option widgets are bound both ways to SessionOptions: setOptions() fills them without
// emitting, options() reads them, and any user change emits optionsChanged(). Fields without a
// control (recordPath) keep the value last passed to setOptions().
//
// F5/F6 are window-wide QShortcuts (Qt::WindowShortcut) owned by the sidebar: they work wherever
// the focus is in the sidebar's window, so the main window must not bind them again (ambiguity).
// They call triggerDetect()/triggerConnect(), which honour the enabled state exactly like the
// buttons. `fonts` may be null and must otherwise outlive the sidebar.
class Sidebar : public QFrame {
    Q_OBJECT
public:
    explicit Sidebar(Fonts* fonts, QWidget* parent = nullptr);

    // Rebuilds the rows; keeps the selection if its id still exists, else selects the first row
    // (or nothing, showing "No devices found"). A changed selection refills the ip/port entries.
    // Exception: with nothing selected and an address typed (typing a different address than the
    // selected row's drops the selection), nothing is auto-selected, so a refresh never undoes it.
    void setDevices(const QList<SidebarDevice>& devices);
    void setScanning(bool scanning);   // disables Detect and shows "Scanning…"

    QString selectedId() const;
    QString manualEndpoint() const;    // "ip:port" from the entries (port defaults to 5555), or ""

    SessionOptions options() const;
    void setOptions(const SessionOptions& options);

    bool forceWireless() const;
    void setForceWireless(bool on);    // no forceWirelessChanged()
    bool externalMode() const;         // "Open in external scrcpy window" (default off)

    // The device context menu (_show_device_menu, extended); each action emits deviceAction(id,
    // <action>) with action = "connect", "connectExternal", "disconnect" (enabled only while the
    // device's session is open), "rename", "screenshot", "copyConnect", "tcpip", "disconnectAdb",
    // "forget" or "options" (also each QAction's data()). Caller owns it.
    QMenu* createDeviceMenu(const QString& id, QWidget* parent = nullptr);

public slots:
    void triggerDetect();    // F5: same as clicking Detect, ignored while it is disabled
    void triggerConnect();   // F6: same as clicking Connect, ignored while it is disabled

signals:
    void detectRequested();
    void connectRequested(const QString& idOrEndpoint, bool external);   // selected id, else manual endpoint
    void deviceAction(const QString& id, const QString& action);
    void screenshotRequested(const QString& id);
    void pairRequested();   // "Pair new device…" (Android 11+ wireless debugging)
    void optionsChanged(const sp::SessionOptions& options);
    void forceWirelessChanged(bool on);

private:
    void build();
    QCheckBox* addCheck(QVBoxLayout* col, const QString& objectName, const QString& text);
    void addFieldRow(QVBoxLayout* col, const QString& label, QWidget* field);
    void selectDevice(const QString& id);
    void onEntryEdited();
    void updateButtons();
    void emitOptionsChanged();
    void showDeviceMenu(const QString& id, const QPoint& globalPos);
    const SidebarDevice* device(const QString& id) const;

    Fonts* m_fonts = nullptr;
    QList<SidebarDevice> m_devices;
    QList<DeviceRow*> m_rows;
    QString m_selectedId;
    SessionOptions m_base;      // fields without a control
    bool m_updating = false;    // setOptions() in progress: no optionsChanged()

    QPushButton* m_detect = nullptr;
    QVBoxLayout* m_deviceLayout = nullptr;
    QLabel* m_emptyLabel = nullptr;
    QPushButton* m_screenshot = nullptr;
    QLineEdit* m_ip = nullptr;
    QLineEdit* m_port = nullptr;
    QPushButton* m_pair = nullptr;

    QCheckBox* m_stayAwake = nullptr;
    QCheckBox* m_showTouches = nullptr;
    QCheckBox* m_turnScreenOff = nullptr;
    QCheckBox* m_clipboardAutosync = nullptr;
    QCheckBox* m_powerOffOnClose = nullptr;
    QCheckBox* m_forceWireless = nullptr;
    QComboBox* m_codec = nullptr;
    QSlider* m_bitrate = nullptr;
    QLabel* m_bitrateValue = nullptr;
    QComboBox* m_maxSize = nullptr;

    QCheckBox* m_fullscreen = nullptr;
    QCheckBox* m_alwaysOnTop = nullptr;
    QCheckBox* m_borderless = nullptr;
    QCheckBox* m_viewOnly = nullptr;
    QCheckBox* m_uhidKeyboard = nullptr;
    QLineEdit* m_maxFps = nullptr;
    QComboBox* m_orientation = nullptr;
    QLineEdit* m_crop = nullptr;

    QCheckBox* m_recordEnabled = nullptr;
    QCheckBox* m_autoReconnect = nullptr;
    QCheckBox* m_externalMode = nullptr;
    QPushButton* m_connect = nullptr;
};

} // namespace sp::ui
