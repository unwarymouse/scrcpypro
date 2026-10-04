#include "sp/DeviceRecord.h"

#include <QJsonArray>

namespace sp {

QString DeviceRecord::displayName() const
{
    if (!nickname.isEmpty())
        return nickname;
    if (!model.isEmpty())
        return model;
    if (!endpoints.isEmpty())
        return endpoints.first();
    return id;
}

QString DeviceRecord::primaryEndpoint() const
{
    return endpoints.isEmpty() ? usbSerial : endpoints.first();
}

QJsonObject DeviceRecord::toJson() const
{
    QJsonObject o{
        {"id", id},
        {"nickname", nickname},
        {"model", model},
        {"manufacturer", manufacturer},
        {"android", android},
        {"usbSerial", usbSerial},
        {"endpoints", QJsonArray::fromStringList(endpoints)},
        {"autoConnect", autoConnect},
        {"autoMirror", autoMirror},
        {"optionsOverride", optionsOverride},
    };
    if (lastSeen.isValid())
        o.insert("lastSeen", lastSeen.toUTC().toString(Qt::ISODateWithMs));
    return o;
}

DeviceRecord DeviceRecord::fromJson(const QJsonObject& o)
{
    DeviceRecord r;
    r.id = o.value("id").toString();
    r.nickname = o.value("nickname").toString();
    r.model = o.value("model").toString();
    r.manufacturer = o.value("manufacturer").toString();
    r.android = o.value("android").toString();
    r.usbSerial = o.value("usbSerial").toString();
    for (const QJsonValue& v : o.value("endpoints").toArray()) {
        const QString ep = v.toString().trimmed();
        if (!ep.isEmpty() && !r.endpoints.contains(ep))
            r.endpoints.append(ep);
    }
    r.autoConnect = o.value("autoConnect").toBool(r.autoConnect);
    r.autoMirror = o.value("autoMirror").toBool(r.autoMirror);
    const QString seen = o.value("lastSeen").toString();
    if (!seen.isEmpty())
        r.lastSeen = QDateTime::fromString(seen, Qt::ISODateWithMs).toUTC();
    r.optionsOverride = o.value("optionsOverride").toObject();
    return r;
}

} // namespace sp
