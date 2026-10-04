#include "sp/DeviceStore.h"

#include "JsonFile.h"

#include <QJsonArray>
#include <QRegularExpression>

#include <algorithm>
#include <utility>

namespace sp {

namespace {

constexpr int kFormatVersion = 1;

void moveToFront(QStringList& list, const QString& value)
{
    list.removeAll(value);
    list.prepend(value);
}

void appendMissing(QStringList& list, const QStringList& values)
{
    for (const QString& v : values)
        if (!list.contains(v))
            list.append(v);
}

} // namespace

DeviceStore::DeviceStore(QString filePath, QObject* parent)
    : QObject(parent), m_path(std::move(filePath))
{
}

bool DeviceStore::load()
{
    QJsonObject root;
    switch (jsonfile::readObject(m_path, root)) {
    case jsonfile::ReadStatus::Missing:
        if (!m_records.isEmpty()) {
            m_records.clear();
            emit changed();
        }
        return true;
    case jsonfile::ReadStatus::Malformed:
        return false;
    case jsonfile::ReadStatus::Ok:
        break;
    }
    const QJsonValue devices = root.value("devices");
    if (!devices.isArray())
        return false;

    QList<DeviceRecord> records;
    for (const QJsonValue& v : devices.toArray()) {
        if (!v.isObject())
            continue;
        DeviceRecord r = DeviceRecord::fromJson(v.toObject());
        const bool duplicate = std::any_of(records.cbegin(), records.cend(),
                                           [&](const DeviceRecord& o) { return o.id == r.id; });
        if (!r.id.isEmpty() && !duplicate)
            records.append(std::move(r));
    }
    m_records = std::move(records);
    emit changed();
    return true;
}

bool DeviceStore::save() const
{
    QJsonArray devices;
    for (const DeviceRecord& r : this->devices())
        devices.append(r.toJson());
    return jsonfile::writeObjectAtomic(m_path, {{"version", kFormatVersion}, {"devices", devices}});
}

QList<DeviceRecord> DeviceStore::devices() const
{
    QList<DeviceRecord> sorted = m_records;
    std::stable_sort(sorted.begin(), sorted.end(), [](const DeviceRecord& a, const DeviceRecord& b) {
        if (a.lastSeen.isValid() != b.lastSeen.isValid())
            return a.lastSeen.isValid();
        if (a.lastSeen != b.lastSeen)
            return a.lastSeen > b.lastSeen;
        return a.id < b.id;
    });
    return sorted;
}

std::optional<DeviceRecord> DeviceStore::byId(const QString& id) const
{
    const int i = indexOfId(id);
    return i < 0 ? std::nullopt : std::optional<DeviceRecord>(m_records.at(i));
}

std::optional<DeviceRecord> DeviceStore::byEndpoint(const QString& ipPort) const
{
    const int i = indexOfEndpoint(ipPort.trimmed());
    return i < 0 ? std::nullopt : std::optional<DeviceRecord>(m_records.at(i));
}

DeviceRecord DeviceStore::remember(const QString& endpointIn, const QString& hwSerialIn,
                                   const QString& model, const QString& manufacturer,
                                   const QString& android)
{
    const QString endpoint = endpointIn.trimmed();
    const QString hwSerial = hwSerialIn.trimmed();
    if (endpoint.isEmpty() && hwSerial.isEmpty())
        return {};

    DeviceRecord rec;
    if (!hwSerial.isEmpty()) {
        const int hwIdx = indexOfId(hwSerial);
        const bool created = hwIdx < 0;
        if (created)
            rec.id = hwSerial;
        else
            rec = m_records.at(hwIdx);

        if (!endpoint.isEmpty()) {
            for (qsizetype i = m_records.size() - 1; i >= 0; --i) {
                DeviceRecord& other = m_records[i];
                if (other.id == rec.id || !other.endpoints.contains(endpoint))
                    continue;
                if (other.hasHardwareId()) {
                    other.endpoints.removeAll(endpoint);   // the ip:port now belongs to this device
                    continue;
                }
                // fold the endpoint-only record into the hardware record
                appendMissing(rec.endpoints, other.endpoints);
                for (auto field : {&DeviceRecord::nickname, &DeviceRecord::model,
                                   &DeviceRecord::manufacturer, &DeviceRecord::android,
                                   &DeviceRecord::usbSerial})
                    if ((rec.*field).isEmpty())
                        rec.*field = other.*field;
                if (rec.optionsOverride.isEmpty())
                    rec.optionsOverride = other.optionsOverride;
                if (created) {
                    rec.autoConnect = other.autoConnect;
                    rec.autoMirror = other.autoMirror;
                }
                m_records.removeAt(i);
            }
        } else {
            rec.usbSerial = hwSerial;
        }
    } else {
        const int epIdx = indexOfEndpoint(endpoint);
        if (epIdx >= 0)
            rec = m_records.at(epIdx);
        else
            rec.id = QStringLiteral("ep:") + endpoint;
    }

    if (!endpoint.isEmpty())
        moveToFront(rec.endpoints, endpoint);
    if (!model.isEmpty())
        rec.model = model;
    if (!manufacturer.isEmpty())
        rec.manufacturer = manufacturer;
    if (!android.isEmpty())
        rec.android = android;
    rec.lastSeen = QDateTime::currentDateTimeUtc();

    const int idx = indexOfId(rec.id);
    if (idx >= 0)
        m_records[idx] = rec;
    else
        m_records.append(rec);
    emit changed();
    return rec;
}

void DeviceStore::upsert(const DeviceRecord& record)
{
    if (record.id.isEmpty())
        return;
    const int idx = indexOfId(record.id);
    if (idx >= 0)
        m_records[idx] = record;
    else
        m_records.append(record);
    emit changed();
}

void DeviceStore::forget(const QString& id)
{
    const int idx = indexOfId(id);
    if (idx < 0)
        return;
    m_records.removeAt(idx);
    emit changed();
}

void DeviceStore::rename(const QString& id, const QString& nickname)
{
    const int idx = indexOfId(id);
    const QString name = nickname.trimmed();
    if (idx < 0 || m_records.at(idx).nickname == name)
        return;
    m_records[idx].nickname = name;
    emit changed();
}

int DeviceStore::importLegacy(const QString& legacySettingsPath)
{
    static const QRegularExpression kIpPort(QStringLiteral(R"(^\d+\.\d+\.\d+\.\d+:\d+$)"));

    QJsonObject root;
    if (jsonfile::readObject(legacySettingsPath, root) != jsonfile::ReadStatus::Ok)
        return 0;

    int added = 0;
    for (const QJsonValue& v : root.value("known_devices").toArray()) {
        const QString endpoint = v.toString().trimmed();
        if (!kIpPort.match(endpoint).hasMatch() || indexOfEndpoint(endpoint) >= 0)
            continue;
        DeviceRecord r;
        r.id = QStringLiteral("ep:") + endpoint;
        r.endpoints = {endpoint};
        m_records.append(r);
        ++added;
    }
    if (added > 0)
        emit changed();
    return added;
}

QStringList DeviceStore::autoConnectEndpoints() const
{
    QStringList out;
    for (const DeviceRecord& r : devices())
        if (r.autoConnect)
            appendMissing(out, r.endpoints);
    return out;
}

int DeviceStore::indexOfId(const QString& id) const
{
    for (qsizetype i = 0; i < m_records.size(); ++i)
        if (m_records.at(i).id == id)
            return int(i);
    return -1;
}

int DeviceStore::indexOfEndpoint(const QString& endpoint) const
{
    if (endpoint.isEmpty())
        return -1;
    for (qsizetype i = 0; i < m_records.size(); ++i)
        if (m_records.at(i).endpoints.contains(endpoint))
            return int(i);
    return -1;
}

} // namespace sp
