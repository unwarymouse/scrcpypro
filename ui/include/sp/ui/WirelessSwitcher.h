#pragma once

#include <QColor>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>
#include <map>
#include <memory>

namespace sp {
class AdbClient;
struct AdbResult;
} // namespace sp

namespace sp::ui {

// Moves a USB-attached device to adb over Wi-Fi. Used by Force Wireless (before a tab opens) and
// by the device menu's "switch to Wi-Fi":
//
//   start() -> `adb -s <usb> shell ip -f inet addr show wlan0` (else `shell ip route`)
//     -> `adb -s <usb> tcpip 5555` -> `adb connect <ip>:5555` (up to 3 tries while adbd restarts)
//     -> done("<ip>:5555", ""); a failed step: done("", "<step>").
//
// The address is read first, so with NoAddress::Fail a device without Wi-Fi never has its adbd
// restarted. Every command is logged with its result, each line starting with the log prefix.
class WirelessSwitcher : public QObject {
    Q_OBJECT
public:
    static constexpr int kPort = 5555;

    // A device whose Wi-Fi address cannot be read: stop there, or still run `adb tcpip` (so the
    // user can connect to an address they know, e.g. a wired one) and then report the failed step.
    enum class NoAddress { Fail, StillEnableTcpip };
    using Done = std::function<void(const QString& endpoint, const QString& failedStep)>;

    WirelessSwitcher(QString logPrefix, NoAddress noAddress, QObject* parent = nullptr);
    ~WirelessSwitcher() override;

    // One switch per serial at a time (a second start() while one runs is ignored). `done` runs on
    // this thread, never after cancelAll() or the destructor.
    void start(AdbClient* adb, const QString& usbSerial, const QColor& color, Done done);
    bool isSwitching(const QString& usbSerial) const;
    void cancelAll();

signals:
    void log(const QString& line, const QString& serial, const QColor& color);

private:
    struct Switch;
    using Step = std::function<void(Switch& s, const AdbResult& r, const QString& out)>;

    Switch* find(const QString& usbSerial, quint64 token) const;
    void run(const QString& usbSerial, const QStringList& args, int timeoutMs, Step next);
    void logStep(const Switch& s, const QStringList& args, const QString& result);
    void readAddress(const QString& usbSerial, bool viaRoute);
    void tcpip(const QString& usbSerial);
    void connectLater(const QString& usbSerial);
    void connectNow(const QString& usbSerial);
    void finish(const QString& usbSerial, const QString& failedStep);

    QString m_prefix;
    NoAddress m_noAddress;
    quint64 m_nextToken = 1;
    std::map<QString, std::unique_ptr<Switch>> m_switches;   // by USB serial
};

} // namespace sp::ui
