#include "sp/ui/DeviceDirectory.h"

#include "sp/DeviceStore.h"
#include "sp/SessionOptions.h"

#include <QDateTime>

#include <algorithm>

namespace sp::ui {

namespace {

bool sameDevice(const DeviceRecord& r, const DiscoveredDevice& d)
{
    return (!d.hwSerial.isEmpty() && d.hwSerial == r.id) || r.endpoints.contains(d.entry.serial)
        || (!r.usbSerial.isEmpty() && r.usbSerial == d.entry.serial);
}

// The trimmed id or serial. An "ep:<endpoint>" id no record has any more (Detect merged the record
// into its hardware serial's, or it was forgotten) is that endpoint, never an adb serial "ep:...".
QString currentKey(const DeviceStore& store, const QString& idOrSerial)
{
    const QString key = idOrSerial.trimmed();
    return key.startsWith(QLatin1String("ep:")) && !store.byId(key) ? key.mid(3) : key;
}

// "Android 16 · 87%"-style details of an online device.
QStringList detailParts(const DiscoveredDevice& d)
{
    QStringList parts;
    if (!d.android.isEmpty())
        parts << QStringLiteral("Android %1").arg(d.android);
    if (d.battery >= 0)
        parts << QStringLiteral("%1%").arg(d.battery);
    return parts;
}

} // namespace

DeviceDirectory::DeviceDirectory(DeviceStore* store)
    : m_store(store)
{
}

void DeviceDirectory::setOnline(const QList<DiscoveredDevice>& online, const QStringList& unreachable)
{
    m_online = online;
    m_unreachable = unreachable;
}

const DiscoveredDevice* DeviceDirectory::onlineDevice(const QString& serial) const
{
    for (const DiscoveredDevice& d : m_online)
        if (d.entry.serial == serial)
            return &d;
    return nullptr;
}

bool DeviceDirectory::isOnline(const DeviceRecord& record) const
{
    return std::any_of(m_online.cbegin(), m_online.cend(),
                       [&record](const DiscoveredDevice& d) { return sameDevice(record, d); });
}

QString DeviceDirectory::serialFor(const QString& idOrSerial) const
{
    const QString key = currentKey(*m_store, idOrSerial);
    if (const std::optional<DeviceRecord> r = m_store->byId(key)) {
        const DiscoveredDevice* best = nullptr;
        for (const DiscoveredDevice& d : m_online) {
            if (sameDevice(*r, d) && (!best || (d.entry.isWireless() && !best->entry.isWireless())))
                best = &d;
        }
        return best ? best->entry.serial : r->primaryEndpoint();
    }
    return key;
}

QStringList DeviceDirectory::sessionKeys(const QString& idOrSerial) const
{
    const QString key = currentKey(*m_store, idOrSerial);
    QStringList keys{key, serialFor(key)};
    std::optional<DeviceRecord> r = remembered(key);
    if (!r) {
        for (const DeviceRecord& d : m_store->devices()) {
            if (!d.usbSerial.isEmpty() && d.usbSerial == key) {
                r = d;
                break;
            }
        }
    }
    QString hw = r ? r->id : QString();
    if (const DiscoveredDevice* d = onlineDevice(key); d && !d->hwSerial.isEmpty()) {
        hw = d->hwSerial;
        if (!r)
            r = m_store->byId(hw);
    }
    if (r)
        keys << r->endpoints << r->usbSerial;
    if (!hw.isEmpty()) {   // the same device online under another transport
        for (const DiscoveredDevice& d : m_online)
            if (d.hwSerial == hw)
                keys << d.entry.serial;
    }
    return keys;
}

std::optional<DeviceRecord> DeviceDirectory::remembered(const QString& idOrEndpoint) const
{
    const QString key = currentKey(*m_store, idOrEndpoint);
    std::optional<DeviceRecord> r = m_store->byId(key);
    return r ? r : m_store->byEndpoint(key);
}

std::optional<DeviceRecord> DeviceDirectory::recordFor(const QString& idOrSerial, const QString& serial) const
{
    std::optional<DeviceRecord> r = m_store->byId(idOrSerial.trimmed());
    if (!r)
        r = m_store->byEndpoint(serial);
    if (!r) {
        if (const DiscoveredDevice* d = onlineDevice(serial); d && !d->hwSerial.isEmpty())
            r = m_store->byId(d->hwSerial);
    }
    return r;
}

QString DeviceDirectory::onlineWirelessSerial(const QString& usbSerial) const
{
    const DiscoveredDevice* usb = onlineDevice(usbSerial);
    const QString hw = usb && !usb->hwSerial.isEmpty() ? usb->hwSerial : usbSerial;
    const std::optional<DeviceRecord> r = m_store->byId(hw);
    for (const DiscoveredDevice& d : m_online)
        if (d.entry.isWireless() && ((!d.hwSerial.isEmpty() && d.hwSerial == hw) || (r && sameDevice(*r, d))))
            return d.entry.serial;
    return {};
}

QString DeviceDirectory::title(const QString& idOrEndpoint, const QString& serial) const
{
    const DiscoveredDevice* d = onlineDevice(serial);
    std::optional<DeviceRecord> r = m_store->byEndpoint(serial);
    if (!r && d && !d->hwSerial.isEmpty())
        r = m_store->byId(d->hwSerial);
    if (!r)
        r = m_store->byId(idOrEndpoint.trimmed());
    if (r)
        return r->displayName();
    if (d && !d->model.isEmpty())
        return d->model;
    return serial;
}

QString DeviceDirectory::infoLine(const QString& serial) const
{
    const DiscoveredDevice* d = onlineDevice(serial);
    if (!d)
        return {};
    QStringList parts;
    for (const QString& part : {d->manufacturer, d->model})
        if (!part.isEmpty())
            parts << part;
    if (!d->android.isEmpty())
        parts << QStringLiteral("Android %1").arg(d->android);
    if (d->battery >= 0)
        parts << QStringLiteral("\U0001F50B %1%").arg(d->battery);
    return parts.join(QStringLiteral(" · "));
}

QList<SidebarDevice> DeviceDirectory::rows(const SessionLookup& sessionOf) const
{
    QList<SidebarDevice> rows;
    QList<bool> claimed(m_online.size(), false);

    const auto markSession = [&sessionOf](SidebarDevice& d, const QStringList& serials) {
        for (const QString& serial : serials)
            if (!serial.isEmpty() && sessionOf(serial, &d.connected, &d.sessionColor))
                return;
    };

    for (const DeviceRecord& r : m_store->devices()) {
        SidebarDevice d;
        d.id = r.id;
        d.title = r.displayName();
        qsizetype match = -1;
        QStringList onlineSerials;   // every transport it is online over: a session under any marks it
        for (qsizetype i = 0; i < m_online.size(); ++i) {
            if (claimed.at(i) || !sameDevice(r, m_online.at(i)))
                continue;
            claimed[i] = true;   // a device online over USB and Wi-Fi is still one row
            onlineSerials << m_online.at(i).entry.serial;
            if (match < 0 || (m_online.at(i).entry.isWireless() && !m_online.at(match).entry.isWireless()))
                match = i;
        }
        if (match >= 0) {
            const DiscoveredDevice& o = m_online.at(match);
            const QString serial = o.entry.serial;
            QString where = serial;
            if (!o.entry.isWireless())
                where = QStringLiteral("USB %1").arg(serial);
            else if (!SessionOptions::isWirelessSerial(serial) && !r.endpoints.isEmpty())
                where = r.endpoints.first();   // shorter than the mDNS serial
            d.online = true;
            d.serialOrEndpoint = serial;
            d.subtitle = (QStringList{where} + detailParts(o)).join(QStringLiteral(" · "));
        } else {
            d.serialOrEndpoint = r.primaryEndpoint();
            const bool unreachable = std::any_of(r.endpoints.cbegin(), r.endpoints.cend(),
                                                 [this](const QString& ep) { return m_unreachable.contains(ep); });
            d.subtitle = QStringLiteral("%1 · %2").arg(d.serialOrEndpoint.isEmpty() ? r.id : d.serialOrEndpoint,
                                                       unreachable ? QStringLiteral("unreachable") : QStringLiteral("offline"));
        }
        markSession(d, QStringList{d.serialOrEndpoint} + onlineSerials + r.endpoints + QStringList{r.usbSerial});
        rows << d;
    }

    for (qsizetype i = 0; i < m_online.size(); ++i) {
        if (claimed.at(i))
            continue;
        // Not remembered, but online over USB and Wi-Fi: still one row (Wi-Fi preferred, as above),
        // and a session under either serial marks it.
        qsizetype pick = i;
        QStringList serials{m_online.at(i).entry.serial};
        const QString hw = m_online.at(i).hwSerial;
        for (qsizetype j = i + 1; !hw.isEmpty() && j < m_online.size(); ++j) {
            if (claimed.at(j) || m_online.at(j).hwSerial != hw)
                continue;
            claimed[j] = true;
            serials << m_online.at(j).entry.serial;
            if (m_online.at(j).entry.isWireless() && !m_online.at(pick).entry.isWireless())
                pick = j;
        }
        const DiscoveredDevice& o = m_online.at(pick);
        serials.removeOne(o.entry.serial);
        serials.prepend(o.entry.serial);
        SidebarDevice d;
        d.id = o.entry.serial;
        d.title = o.model.isEmpty() ? o.entry.serial : o.model;
        d.serialOrEndpoint = o.entry.serial;
        d.online = true;
        const QString where = SessionOptions::isWirelessSerial(o.entry.serial) || o.entry.isWireless()
            ? o.entry.serial
            : QStringLiteral("USB %1").arg(o.entry.serial);
        d.subtitle = (QStringList{where} + detailParts(o)).join(QStringLiteral(" · "));
        markSession(d, serials);
        rows << d;
    }
    return rows;
}

QString DeviceDirectory::rememberOnConnect(const QString& serial)
{
    const bool wireless = SessionOptions::isWirelessSerial(serial);
    const DiscoveredDevice* d = onlineDevice(serial);
    const QString hw = d && !d->hwSerial.isEmpty() ? d->hwSerial : (wireless ? QString() : serial);
    std::optional<DeviceRecord> known = wireless ? m_store->byEndpoint(serial) : std::nullopt;
    if (!known && !hw.isEmpty())
        known = m_store->byId(hw);
    if (known) {   // a connect is a sighting too: refresh lastSeen (the store's order follows it)
        known->lastSeen = QDateTime::currentDateTimeUtc();
        m_store->upsert(*known);
        m_store->save();
        return {};
    }
    m_store->remember(wireless ? serial : QString(), hw, d ? d->model : QString(), d ? d->manufacturer : QString(),
                      d ? d->android : QString());
    m_store->save();
    return wireless ? QStringLiteral("Saved %1 for auto-connect on next startup.").arg(serial)
                    : QStringLiteral("Remembered %1.").arg(serial);
}

void DeviceDirectory::rememberSwitchedEndpoint(const QString& usbSerial, const QString& endpoint)
{
    const DiscoveredDevice* d = onlineDevice(usbSerial);
    const QString hw = d && !d->hwSerial.isEmpty() ? d->hwSerial : usbSerial;
    DeviceRecord r = m_store->remember(endpoint, hw, d ? d->model : QString(), d ? d->manufacturer : QString(),
                                       d ? d->android : QString());
    if (r.usbSerial.isEmpty()) {
        r.usbSerial = usbSerial;
        m_store->upsert(r);
    }
    m_store->save();
}

} // namespace sp::ui
