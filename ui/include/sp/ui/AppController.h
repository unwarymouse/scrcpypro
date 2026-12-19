#pragma once

#include "sp/Discovery.h"
#include "sp/SessionOptions.h"
#include "sp/ui/DeviceRow.h"

#include <QColor>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>
#include <optional>

namespace sp {
class AdbClient;
struct DeviceRecord;
class DeviceStore;
class Settings;
} // namespace sp

namespace sp::ui {

class AdbTasks;
class DeviceDirectory;
class DeviceOptionsDialog;
class ExternalSessionManager;
class Fonts;
class LayoutDialog;
class MainWindow;
class NativeSessionManager;
class PairDialog;
class SettingsDialog;
class TrayController;

// Wires the application together (the retired Python launcher's App class minus its widgets):
// owns Settings (<configDir>/settings.json), DeviceStore (<configDir>/devices.json), the fonts,
// the main window, the AdbClient, Discovery and the mirroring sessions.
//
// Native sessions (connectTo(..., external=false), the default) mirror the device in a tab of the
// main window (NativeSessionManager: ScrcpySession + SessionTab). External sessions run a stock
// scrcpy per device (ExternalSessionManager: output in the console under the session colour,
// auto-reconnect for wireless devices). One session per device, of either kind. Which device a
// store id, serial or endpoint means is DeviceDirectory's; one-off adb jobs are AdbTasks'. A new device is remembered once its first session connects (external:
// scrcpy started; native: first frame streamed). The slots that take a serial also accept a
// device-store id or an endpoint.
//
// Force Wireless ADB (Settings::forceWirelessAdb, on by default): a native connect that resolves to
// a USB serial mirrors over Wi-Fi instead: the device's Wi-Fi serial when it is online too, else
// NativeSessionManager::switchToWireless() (adb tcpip 5555 + adb connect <its Wi-Fi IP>:5555)
// first, after which the device's record gains the endpoint; any failed step mirrors over USB.
// External windows get scrcpy's own --tcpip.
//
// Auto-mirror: once the startup Detect pass ends, every remembered device with autoMirror that is
// online gets a native tab (store order, one connectTo() each); later Detects never do this.
class AppController : public QObject {
    Q_OBJECT
public:
    explicit AppController(const QString& configDir, QObject* parent = nullptr);
    ~AppController() override;

    // Tests inject a fake (call before startup(); not owned, must outlive the controller). Default:
    // Settings::adbPathOverride, else AdbClient::locateBundledAdb() (else adb next to scrcpy).
    void setAdbClient(AdbClient* adb);
    // Arguments put before the scrcpy CLI args, e.g. {"fake_scrcpy_bin.py"} with scrcpy path "python".
    void setExternalPrefixArgsForTests(const QStringList& prefixArgs);
    // Asks for the recording file when a connect has recording on (`suggested` = default path);
    // "" cancels the connect. Also the session tabs' Record button ("" = not recording).
    // Default: a QFileDialog. Tests replace it.
    void setRecordPathPicker(std::function<QString(const QString& suggested)> picker);
    // Native sessions: the scrcpy-server jar to push (default: the bundled one) and the local port
    // range of the tunnel (default: ServerDeployer's).
    void setServerJarPathForTests(const QString& path);
    void setNativePortRangeForTests(int first, int last);

    MainWindow* window();
    Settings* settings();
    DeviceStore* store();
    bool hasSession(const QString& serial) const;   // external or native, keyed by exactly this serial
    int sessionCount() const;                       // external + native

    // Show the window; log the adb/scrcpy/server paths; if settings.restartAdbOnLaunch:
    // kill-server/start-server (async) and `adb tcpip <port>` for the last known device when
    // forceWirelessAdb; import the Python launcher's known devices on first run; then Detect,
    // whose end auto-mirrors the online autoMirror devices.
    void startup();
    // Stop every session (graceful), save settings and store; shutdownFinished() once all
    // sessions have exited (at most ~4 s). main() quits the application on it.
    void shutdown();

public slots:
    void detect();
    void connectTo(const QString& idOrEndpoint, bool external);
    void disconnectSession(const QString& serial);
    void takeAdbScreenshot(const QString& serial);   // asks for the file, then saveAdbScreenshot()
    void saveAdbScreenshot(const QString& serial, const QString& path);   // `adb exec-out screencap -p`, raw bytes
    void forgetDevice(const QString& id);
    void renameDevice(const QString& id);
    void disconnectAdb(const QString& serial);
    void switchToTcpip(const QString& serial);
    void copyConnectCommand(const QString& serial);
    // The pairing wizard (one at a time); on success the endpoint is remembered, then Detect.
    void openPairDialog();
    // The device menu's "Options override…" (one dialog at a time): nickname, auto-connect,
    // auto-mirror and the per-device options of a remembered device; OK saves the store.
    void openDeviceOptions(const QString& id);
    // The sidebar's "Layout…" (one dialog at a time), then applyLayout().
    void openLayoutDialog();
    // Single pane, or the two devices side by side in one tab: saves the choice and mirrors the
    // ones without a live session.
    void applyLayout(bool dual, const QString& leftId, const QString& rightId);

signals:
    void detectFinished();     // a Detect pass ended and the sidebar rows were rebuilt
    void shutdownFinished();

private:
    AdbClient* adb();
    Discovery* discovery();
    void log(const QString& text, const QString& prefix = {}, const QColor& color = {});
    void logPaths();
    void importLegacyDevices();
    void restartAdbServer();
    void enableTcpipForLastDevice();
    // Detect now, or once the running pass ends (adb changed the device list after it started:
    // a pairing, `adb disconnect`, a switch to Wi-Fi).
    void requestDetect();
    void onDiscoveryFinished(const QList<DiscoveredDevice>& online, const QStringList& unreachable);
    void rebuildRows();
    QList<SidebarDevice> deviceRows() const;
    // Tells the native sessions which two share a tab (Settings::dualPane and its device ids), and
    // keeps those ids current: a device's id changes when it is remembered or its record merged.
    void syncPair();
    void onDeviceAction(const QString& id, const QString& action);
    void openSettings();
    void onPaired(const QString& endpoint);
    void applyDeviceOptions(const QString& id, const DeviceRecord& edited);
    // A remembered device as it is now (by id, else by one of its endpoints): a Detect pass may have
    // merged it into its hardware-serial record while a dialog was open. nullopt = forgotten.
    std::optional<DeviceRecord> currentRecord(const QString& id, const QStringList& endpoints) const;
    void autoMirrorOnStartup();
    void applySettings();

    QString scrcpyPath() const;
    SessionOptions optionsFor(const QString& idOrSerial, const QString& serial) const;

    // The serial an existing session (either kind) of this device runs under (one of
    // DeviceDirectory::sessionKeys()). "" = none.
    QString existingSessionKey(const QString& idOrSerial) const;
    void logDeviceInfo(const QString& serial, const QColor& color);
    void connectNative(const QString& idOrEndpoint, const QString& serial);
    bool openNative(const QString& idOrEndpoint, const QString& serial, const QString& infoSerial,
                    const SessionOptions& options, const QString& recordPath, const QColor& color);
    QString recordDir() const;                       // Settings::recordDir, else the Videos folder
    QString pickRecordPath(const QString& serial);   // the record picker; "" = cancelled
    void rememberOnConnect(const QString& serial, const QColor& color);   // the known-devices rule
    void onNativeStreaming(const QString& serial);
    void afterSessionEnded(const QString& ip);

    void onExternalStarted(const QString& serial, bool reconnected);
    void updateTitle();
    void finishShutdown();

    QString m_configDir;
    bool m_storeExisted = false;     // devices.json was there at construction: no legacy import
    QStringList m_startupNotes;      // logged by startup() (settings import, unreadable files)
    QStringList m_startupToasts;     // shown by startup() (an unreadable file moved aside)
    std::unique_ptr<Settings> m_settings;
    std::unique_ptr<DeviceStore> m_store;
    std::unique_ptr<Fonts> m_fonts;
    std::unique_ptr<AdbClient> m_ownedAdb;
    AdbClient* m_adb = nullptr;
    std::unique_ptr<Discovery> m_discovery;
    std::unique_ptr<MainWindow> m_window;   // after the objects it points at: destroyed first
    TrayController* m_tray = nullptr;
    QPointer<SettingsDialog> m_settingsDialog;
    QPointer<PairDialog> m_pairDialog;
    QPointer<DeviceOptionsDialog> m_deviceOptionsDialog;
    QPointer<LayoutDialog> m_layoutDialog;
    QString m_pairSerials[2];   // what the pair's ids last resolved to: finds a device whose id changed
    QString m_adbOverrideInUse;

    std::function<QString(const QString&)> m_recordPathPicker;
    std::unique_ptr<DeviceDirectory> m_devices;      // the store + the last Detect pass
    std::unique_ptr<AdbTasks> m_adbTasks;
    std::unique_ptr<ExternalSessionManager> m_external;
    std::unique_ptr<NativeSessionManager> m_native;   // before m_window is destroyed (its tabs)
    QString m_serverJarForTests;
    int m_colorIndex = 0;
    bool m_shuttingDown = false;
    bool m_autoMirroring = false;   // inside autoMirrorOnStartup(): a recording gets its name without a dialog
    bool m_detectAgain = false;      // requestDetect() during a Detect pass: run another when it ends
    bool m_startupDiscovery = false; // set by startup(), consumed by the first Detect pass to end (auto-mirror)
    bool m_shutdownDone = false;
};

} // namespace sp::ui
