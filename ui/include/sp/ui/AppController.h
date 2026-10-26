#pragma once

#include "sp/Discovery.h"
#include "sp/SessionOptions.h"

#include <QColor>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>

#include <functional>
#include <map>
#include <memory>

namespace sp {
class AdbClient;
struct DeviceRecord;
class DeviceStore;
class ExternalSession;
class Settings;
} // namespace sp

namespace sp::ui {

class DeviceOptionsDialog;
class Fonts;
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
// scrcpy per device, its output in the console under the session colour, auto-reconnect for
// wireless devices (3 tries, 2 s apart; never after a user stop or exit code 0). One session per
// serial, of either kind. A new device is remembered once its first session connects (external:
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

signals:
    void detectFinished();     // a Detect pass ended and the sidebar rows were rebuilt
    void shutdownFinished();

private:
    struct Session;

    AdbClient* adb();
    Discovery* discovery();
    void log(const QString& text, const QString& prefix = {}, const QColor& color = {});
    void logPaths();
    void importLegacyDevices();
    void restartAdbServer();
    void enableTcpipForLastDevice();
    void onDiscoveryFinished(const QList<DiscoveredDevice>& online, const QStringList& unreachable);
    void rebuildRows();
    void onDeviceAction(const QString& id, const QString& action);
    void openSettings();
    void onPaired(const QString& endpoint);
    void applyDeviceOptions(const QString& id, const DeviceRecord& edited);
    void autoMirrorOnStartup();
    void applySettings();

    QString scrcpyPath() const;
    QString adbPathForScrcpy();   // absolute path of our adb for env ADB of external scrcpy, "" if unresolved
    QString serialFor(const QString& idOrSerial) const;
    const DiscoveredDevice* onlineDevice(const QString& serial) const;
    SessionOptions optionsFor(const QString& idOrSerial, const QString& serial) const;

    // The serial an existing session (either kind) of this device runs under: the input itself, what serialFor()
    // resolves it to, or any endpoint / USB serial of its device record (or of the same online device). "" = none.
    QString existingSessionKey(const QString& idOrSerial) const;
    void logDeviceInfo(const QString& serial, const QColor& color);
    void connectNative(const QString& idOrEndpoint, const QString& serial);
    bool openNative(const QString& idOrEndpoint, const QString& serial, const QString& infoSerial,
                    const SessionOptions& options, const QString& recordPath, const QColor& color);
    QString onlineWirelessSerial(const QString& usbSerial) const;
    void rememberSwitchedEndpoint(const QString& usbSerial, const QString& endpoint, const QColor& color);
    QString nativeTitle(const QString& idOrEndpoint, const QString& serial) const;
    QString recordDir() const;                       // Settings::recordDir, else the Videos folder
    QString pickRecordPath(const QString& serial);   // the record picker; "" = cancelled
    void rememberOnConnect(const QString& serial, const QColor& color);   // the known-devices rule
    void onNativeStreaming(const QString& serial);
    void afterSessionEnded(const QString& ip);

    Session* liveSession(const QString& serial, quint64 token);
    void launch(const QString& serial, quint64 token);
    void startProcess(Session* s);
    void onSessionStarted(const QString& serial, quint64 token);
    void onSessionExited(const QString& serial, quint64 token, int code, bool failedToStart);
    void endSession(const QString& serial);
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
    QString m_adbOverrideInUse;

    QStringList m_externalPrefix;
    std::function<QString(const QString&)> m_recordPathPicker;
    QList<DiscoveredDevice> m_online;
    QStringList m_unreachable;
    std::map<QString, std::unique_ptr<Session>> m_sessions;   // external sessions by adb serial
    std::unique_ptr<NativeSessionManager> m_native;           // before m_window is destroyed (its tabs)
    QString m_serverJarForTests;
    quint64 m_nextToken = 1;
    int m_colorIndex = 0;
    bool m_shuttingDown = false;
    bool m_detectAgain = false;      // a pairing landed during a Detect pass: run another when it ends
    bool m_startupDiscovery = false; // set by startup(), consumed by the first Detect pass to end (auto-mirror)
    bool m_shutdownDone = false;
};

} // namespace sp::ui
