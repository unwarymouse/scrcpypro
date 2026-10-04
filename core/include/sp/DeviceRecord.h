#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace sp {

// One remembered device. Keyed by the hardware serial once it is known; until then by the
// endpoint it was first seen at ("ep:<ip:port>").
struct DeviceRecord {
    QString id;                 // hardware serial when known, else "ep:<ip:port>"
    QString nickname, model, manufacturer, android, usbSerial;
    QStringList endpoints;      // ip:port, most recent first, de-duplicated
    bool autoConnect = true, autoMirror = false;
    QDateTime lastSeen;         // UTC; invalid = never seen (e.g. imported)
    QJsonObject optionsOverride;        // sparse SessionOptions json

    QString displayName() const;        // nickname -> model -> first endpoint -> id
    QString primaryEndpoint() const;    // endpoints.first() or usbSerial
    bool hasHardwareId() const { return !id.startsWith(QLatin1String("ep:")); }

    QJsonObject toJson() const;
    static DeviceRecord fromJson(const QJsonObject& o);   // wrong-typed fields keep defaults
};

} // namespace sp
