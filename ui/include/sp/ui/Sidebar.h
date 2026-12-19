#pragma once

#include "sp/SessionOptions.h"
#include "sp/ui/DeviceRow.h"

#include <QFrame>
#include <QList>
#include <QString>

class QCheckBox;
class QLabel;
class QLineEdit;
class QMenu;
class QPushButton;
class QVBoxLayout;

namespace sp::ui {

class Fonts;
class OptionsPanel;

// The left column of the main window (_build_sidebar of the Python launcher, fixed width 300):
// Detect (F5) above a scroll area holding DEVICES (a card of DeviceRow), Screenshot, MANUAL
// CONNECTION (ip, port, "Pair new device…" -> pairRequested()), SCRCPY OPTIONS (topped
// by "Layout…" -> layoutRequested()), WINDOW & INPUT,
// CAPTURE & RELIABILITY, "Open in external scrcpy window", Connect (F6, primary; enabled once a
// row is selected or an IP is typed) and "Settings…" (-> settingsRequested()).
//
// The three option sections are an embedded OptionsPanel (shared with DeviceOptionsDialog), bound
// both ways to SessionOptions: setOptions() fills them without emitting, options() reads them,
// and any user change emits optionsChanged(). Fields without a control (recordPath) keep the value
// last passed to setOptions().
//
// F5/F6 are window-wide QShortcuts (Qt::WindowShortcut) owned by the sidebar: they work wherever
// the focus is in the sidebar's window, so the main window must not bind them again (ambiguity).
// They call triggerDetect()/triggerConnect(), which honour the enabled state exactly like the
// buttons. `fonts` may be null and must otherwise outlive the sidebar.
class Sidebar : public QFrame {
    Q_OBJECT
public:
    explicit Sidebar(Fonts* fonts, QWidget* parent = nullptr);

    // Rebuilds the rows; keeps the selection if its id still exists (or another row has its
    // serialOrEndpoint: the same device under a new id, e.g. after a store merge), else selects the first row
    // (or nothing, showing "No devices found"). A changed selection refills the ip/port entries.
    // Exception: with nothing selected and an address typed (typing a different address than the
    // selected row's drops the selection), nothing is auto-selected, so a refresh never undoes it.
    void setDevices(const QList<SidebarDevice>& devices);
    void setScanning(bool scanning);   // disables Detect and shows "Scanning…"
    QPushButton* settingsButton() const { return m_settings; }   // "Settings…" (objectName "ghost", for the style)

    QString selectedId() const;
    QString manualEndpoint() const;    // "ip:port" from the entries (port defaults to 5555), or "" (also for a port outside 1-65535)

    SessionOptions options() const;
    void setOptions(const SessionOptions& options);

    bool forceWireless() const;
    void setForceWireless(bool on);    // no forceWirelessChanged()
    void setDualPane(bool on);         // the Layout button's tooltip names the current mode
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
    void layoutRequested();     // "Layout…" on top of SCRCPY OPTIONS
    void settingsRequested();   // "Settings…" at the bottom of the column
    void optionsChanged(const sp::SessionOptions& options);
    void forceWirelessChanged(bool on);

private:
    void build();
    void selectDevice(const QString& id);
    void onEntryEdited();
    void updateButtons();
    void showDeviceMenu(const QString& id, const QPoint& globalPos);
    const SidebarDevice* device(const QString& id) const;

    Fonts* m_fonts = nullptr;
    QList<SidebarDevice> m_devices;
    QList<DeviceRow*> m_rows;
    QString m_selectedId;

    QPushButton* m_detect = nullptr;
    QVBoxLayout* m_deviceLayout = nullptr;
    QLabel* m_emptyLabel = nullptr;
    QPushButton* m_screenshot = nullptr;
    QLineEdit* m_ip = nullptr;
    QLineEdit* m_port = nullptr;
    QPushButton* m_pair = nullptr;

    OptionsPanel* m_options = nullptr;
    QPushButton* m_layoutButton = nullptr;
    QCheckBox* m_forceWireless = nullptr;
    QCheckBox* m_externalMode = nullptr;
    QPushButton* m_connect = nullptr;
    QPushButton* m_settings = nullptr;
};

} // namespace sp::ui
