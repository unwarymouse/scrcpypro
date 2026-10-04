#pragma once

#include "sp/DeviceRecord.h"

#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

#include <optional>

namespace sp {

// Remembered devices, persisted as {"version":1,"devices":[DeviceRecord...]}.
// An ip:port belongs to one device at a time: remember() applies this (best-effort);
// upsert() and load() do not enforce it.
class DeviceStore : public QObject {
    Q_OBJECT
public:
    explicit DeviceStore(QString filePath, QObject* parent = nullptr);

    QString filePath() const { return m_path; }
    bool load();                 // missing file -> empty store, returns true; malformed -> false, store untouched
    bool save() const;           // atomic (QSaveFile); creates the directory if missing

    QList<DeviceRecord> devices() const;                 // sorted by lastSeen desc (never seen last)
    std::optional<DeviceRecord> byId(const QString& id) const;
    std::optional<DeviceRecord> byEndpoint(const QString& ipPort) const;

    // Record a sighting. If hwSerial is non-empty and an "ep:" record with this endpoint exists,
    // it is merged into the hw record (endpoints kept; nickname, model, manufacturer, android,
    // usbSerial and options fill what the hw record lacks). A hw sighting also takes the endpoint
    // away from any other hw record. Without an endpoint (USB), usbSerial = hwSerial.
    // Both empty: nothing happens and an empty record is returned.
    DeviceRecord remember(const QString& endpoint, const QString& hwSerial = {},
                          const QString& model = {}, const QString& manufacturer = {},
                          const QString& android = {});
    void upsert(const DeviceRecord& record);   // replace by id, or add; an empty id is ignored
    void forget(const QString& id);
    void rename(const QString& id, const QString& nickname);

    // The Python app's known_devices (from the settings file at this path) -> "ep:" records.
    // Keeps ^\d+\.\d+\.\d+\.\d+:\d+$ entries, de-duplicates, skips endpoints already known.
    // Returns the count added; never writes the legacy file and never saves the store.
    int importLegacy(const QString& legacySettingsPath);

    QStringList autoConnectEndpoints() const;   // every endpoint of every autoConnect record, de-duplicated

signals:
    void changed();

private:
    int indexOfId(const QString& id) const;
    int indexOfEndpoint(const QString& endpoint) const;

    QString m_path;
    QList<DeviceRecord> m_records;
};

} // namespace sp
