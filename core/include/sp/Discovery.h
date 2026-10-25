#pragma once

#include "sp/adb/AdbParse.h"

#include <QList>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>

namespace sp {

class AdbClient;
struct AdbResult;
class DeviceStore;

// One online device found by a Detect pass, with the details fetched from it.
struct DiscoveredDevice
{
    adbparse::DeviceEntry entry;
    QString model, manufacturer, android; // model falls back to devices -l's (underscores -> spaces)
    int battery = -1;                     // -1 = unknown
    QString hwSerial;                     // ro.serialno, empty if unknown
};

// The Detect step. Every adb call is its own process with a short timeout and they run concurrently,
// so one offline device costs at most one timeout, never the sum. Event-driven on the AdbClient's
// thread (which must be this object's thread): run() returns at once and `finished` follows later.
class Discovery : public QObject
{
    Q_OBJECT

public:
    Discovery(AdbClient* adb, DeviceStore* store, QObject* parent = nullptr);

    // 1) adb connect every store autoConnectEndpoint + extraEndpoints in parallel (3 s each)
    // 2) devices -l, together with 3) mdns services (2 s; failures ignored)
    // 4) for each online device: getprop model/manufacturer/version.release/ro.serialno + battery (parallel, 3 s)
    // 5) store->remember(...) for wireless online devices the store already knows (by endpoint or
    //    hardware serial: refreshes lastSeen/model/endpoints), or for every wireless online device
    //    with setRememberNewDevices(true) 6) emit finished.
    // Never blocks and never emits `finished` from inside run(). Calls while running are ignored.
    void run(const QStringList& extraEndpoints = {});
    bool isRunning() const;

    // Off by default: a device is first remembered when the user connects to it, so "Forget"
    // is not undone by the next Detect.
    void setRememberNewDevices(bool on) { m_rememberNew = on; }

signals:
    void log(const QString& line);
    void finished(QList<sp::DiscoveredDevice> online, QStringList unreachableEndpoints);

private:
    void onConnectDone(const QString& endpoint, const AdbResult& result);
    void listDevices();
    void enrich();
    void applyProperty(qsizetype index, const QString& key, const AdbResult& result);
    void stepDone(void (Discovery::*next)());
    void rememberWireless();
    void finish();
    QString endpointFor(const adbparse::DeviceEntry& entry) const;

    AdbClient* m_adb;
    DeviceStore* m_store;
    bool m_running = false;
    bool m_rememberNew = false;
    int m_pending = 0;
    QStringList m_endpoints;
    QSet<QString> m_unreachable;
    QList<adbparse::DeviceEntry> m_entries;
    QList<adbparse::MdnsService> m_mdns;
    QList<DiscoveredDevice> m_online;
};

} // namespace sp
