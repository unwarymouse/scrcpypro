#pragma once

#include "sp/DeviceRecord.h"
#include "sp/Discovery.h"
#include "sp/ui/DeviceRow.h"

#include <QColor>
#include <QList>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

namespace sp {
class DeviceStore;
} // namespace sp

namespace sp::ui {

// What AppController knows about devices: the remembered ones (DeviceStore, not owned) merged with
// the online ones of the last Detect pass. It resolves what the user picked (a store id, an adb
// serial, a typed ip:port) to serials, records, titles and sidebar rows, and applies the
// known-devices rule on a connect. It runs no adb command and knows no session: the controller
// passes a lookup where sessions matter.
class DeviceDirectory {
public:
    explicit DeviceDirectory(DeviceStore* store);

    void setOnline(const QList<DiscoveredDevice>& online, const QStringList& unreachable);
    const QList<DiscoveredDevice>& online() const { return m_online; }
    const DiscoveredDevice* onlineDevice(const QString& serial) const;   // by exactly this adb serial
    bool isOnline(const DeviceRecord& record) const;

    // A store id -> the serial it is online under (wireless preferred), else its first endpoint;
    // anything else (an adb serial, a typed ip:port) is taken as it is.
    QString serialFor(const QString& idOrSerial) const;
    // Every serial a session of this device may run under: the input itself, what serialFor()
    // resolves it to, the endpoints / USB serial of its record, and the serials the same device is
    // online under. May hold empty strings and duplicates.
    QStringList sessionKeys(const QString& idOrSerial) const;
    // The remembered device behind a store id or an endpoint.
    std::optional<DeviceRecord> remembered(const QString& idOrEndpoint) const;
    // The remembered device a connect applies to: by store id, by endpoint (`serial`), or by the
    // hardware serial `serial` is online with.
    std::optional<DeviceRecord> recordFor(const QString& idOrSerial, const QString& serial) const;
    // A device online over USB whose Wi-Fi transport is online too: that serial ("" = none).
    QString onlineWirelessSerial(const QString& usbSerial) const;
    // A tab title: the remembered device's nickname or model, else the online model, else the serial.
    QString title(const QString& idOrEndpoint, const QString& serial) const;
    // "Google · Pixel 8 Pro · Android 16 · 🔋 87%" of an online serial, "" when nothing is known.
    QString infoLine(const QString& serial) const;

    // The sidebar rows: every remembered device (offline ones muted, unreachable endpoints marked)
    // merged with the online devices; online devices nobody remembers (USB) come last, one row per
    // hardware serial (Wi-Fi preferred, like a remembered device).
    // `sessionOf` reports the session running under a serial: false = none, else whether the
    // device counts as connected and the session colour.
    using SessionLookup = std::function<bool(const QString& serial, bool* connected, QColor* color)>;
    QList<SidebarDevice> rows(const SessionLookup& sessionOf) const;

    // The known-devices rule (the Python launcher's): Detect only refreshes devices the store
    // knows; a new one is remembered once the user has connected to it, so Forget sticks. A known
    // device gets its lastSeen refreshed. Saves the store. Returns the console line of a newly
    // remembered device, "" otherwise.
    QString rememberOnConnect(const QString& serial);
    // After a Force Wireless switch: the device (hw serial from Discovery, else the USB serial)
    // keeps its USB serial and gains the endpoint, so its row, options and title follow the Wi-Fi
    // session. Saves the store.
    void rememberSwitchedEndpoint(const QString& usbSerial, const QString& endpoint);

private:
    DeviceStore* m_store;
    QList<DiscoveredDevice> m_online;
    QStringList m_unreachable;
};

} // namespace sp::ui
