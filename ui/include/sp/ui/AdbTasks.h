#pragma once

#include <QObject>
#include <QString>

#include <functional>

namespace sp {
class AdbClient;
struct AdbResult;
} // namespace sp

namespace sp::ui {

class WirelessSwitcher;

// What an adb call ended with, for a console line: its output, "adb failed to start" or
// "timed out after N s".
QString adbResultText(const AdbResult& result, int timeoutMs);

// AppController's one-off adb jobs (no session involved). Each one logs its steps through log();
// the ones that change which devices are reachable end with detectRequested().
class AdbTasks : public QObject {
    Q_OBJECT
public:
    // `adb` is asked for at each use (the controller creates its client lazily).
    explicit AdbTasks(std::function<AdbClient*()> adb, QObject* parent = nullptr);
    ~AdbTasks() override;   // kills and reaps the screencaps still running

    // Port of _restart_adb_server: kill-server (its result does not matter), start-server, then
    // done(). A fresh server makes wireless devices reachable right after a reboot.
    void restartServer(std::function<void()> done);
    // `adb -d tcpip <port>` for the USB-attached device, then detectRequested() 1 s later (adbd restarts).
    void enableTcpip(const QString& port);
    // `adb -s <serial> exec-out screencap -p` into `path` (a raw QProcess: AdbClient normalises
    // line endings); a toast when it is saved.
    void saveScreenshot(const QString& serial, const QString& path);
    // `adb disconnect <serial>`, then detectRequested().
    void disconnectDevice(const QString& serial);
    // USB -> Wi-Fi with a WirelessSwitcher (`adb tcpip 5555` runs even when the address cannot be
    // read), then detectRequested().
    void switchToTcpip(const QString& usbSerial);
    bool isSwitching(const QString& usbSerial) const;   // a switchToTcpip() of this device is running

signals:
    void log(const QString& line);
    void detectRequested();

private:
    std::function<AdbClient*()> m_adb;
    WirelessSwitcher* m_switcher;   // owned (child)
};

} // namespace sp::ui
