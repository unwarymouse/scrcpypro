#include "sp/Discovery.h"

#include "sp/DeviceStore.h"
#include "sp/SessionOptions.h"
#include "sp/adb/AdbClient.h"

#include <QMetaObject>
#include <QPointer>

#include <utility>

namespace sp {

namespace {

constexpr int kConnectTimeoutMs = 3000;
constexpr int kDevicesTimeoutMs = 3000;
constexpr int kMdnsTimeoutMs = 2000;
constexpr int kPropertyTimeoutMs = 3000;

const QString kModel = QStringLiteral("ro.product.model");
const QString kManufacturer = QStringLiteral("ro.product.manufacturer");
const QString kAndroid = QStringLiteral("ro.build.version.release");
const QString kSerialNo = QStringLiteral("ro.serialno");
const QString kBattery = QStringLiteral("battery");

QString failureReason(const AdbResult& r, int timeoutMs)
{
    if (r.failedToStart)
        return QStringLiteral("adb failed to start");
    if (r.timedOut)
        return QStringLiteral("timed out after %1 s").arg(timeoutMs / 1000);
    const QString text = r.combined();
    return text.isEmpty() ? QStringLiteral("exit code %1").arg(r.exitCode) : text.section(QLatin1Char('\n'), 0, 0);
}

} // namespace

Discovery::Discovery(AdbClient* adb, DeviceStore* store, QObject* parent)
    : QObject(parent)
    , m_adb(adb)
    , m_store(store)
{
}

bool Discovery::isRunning() const
{
    return m_running;
}

void Discovery::run(const QStringList& extraEndpoints)
{
    if (m_running)
        return;
    m_running = true;
    m_unreachable.clear();
    m_entries.clear();
    m_mdns.clear();
    m_online.clear();

    m_endpoints.clear();
    const QStringList candidates = (m_store ? m_store->autoConnectEndpoints() : QStringList{}) + extraEndpoints;
    for (const QString& raw : candidates) {
        const QString ep = raw.trimmed();
        if (!ep.isEmpty() && !m_endpoints.contains(ep))
            m_endpoints.append(ep);
    }

    if (m_endpoints.isEmpty()) {
        QMetaObject::invokeMethod(this, &Discovery::listDevices, Qt::QueuedConnection);
        return;
    }

    emit log(QStringLiteral("Detect: connecting %1 known endpoint(s)").arg(m_endpoints.size()));
    // Count first: a failed start may deliver its callback synchronously inside run().
    m_pending = int(m_endpoints.size());
    QPointer<Discovery> self(this);
    for (const QString& ep : std::as_const(m_endpoints)) {
        m_adb->run({QStringLiteral("connect"), ep}, kConnectTimeoutMs, [self, ep](const AdbResult& r) {
            if (self)
                self->onConnectDone(ep, r);
        });
    }
}

void Discovery::onConnectDone(const QString& endpoint, const AdbResult& result)
{
    if (!result.failedToStart && !result.timedOut && adbparse::connectSucceeded(result.combined())) {
        emit log(QStringLiteral("Connected %1").arg(endpoint));
    } else {
        m_unreachable.insert(endpoint);
        emit log(QStringLiteral("%1 unreachable (%2)").arg(endpoint, failureReason(result, kConnectTimeoutMs)));
    }
    stepDone(&Discovery::listDevices);
}

void Discovery::listDevices()
{
    m_pending = 2;
    QPointer<Discovery> self(this);
    m_adb->run({QStringLiteral("devices"), QStringLiteral("-l")}, kDevicesTimeoutMs, [self](const AdbResult& r) {
        if (!self)
            return;
        if (r.ok())
            self->m_entries = adbparse::parseDevicesL(r.stdOut);
        else
            emit self->log(QStringLiteral("adb devices failed (%1)").arg(failureReason(r, kDevicesTimeoutMs)));
        self->stepDone(&Discovery::enrich);
    });
    m_adb->run({QStringLiteral("mdns"), QStringLiteral("services")}, kMdnsTimeoutMs, [self](const AdbResult& r) {
        if (!self)
            return;
        if (r.ok()) // mDNS is optional (backend may be disabled): failures are ignored
            self->m_mdns = adbparse::parseMdnsServices(r.stdOut);
        self->stepDone(&Discovery::enrich);
    });
}

void Discovery::enrich()
{
    for (const adbparse::DeviceEntry& entry : std::as_const(m_entries)) {
        if (!entry.isOnline()) {
            // Otherwise a phone whose "Allow USB debugging?" prompt is still open just isn't there.
            if (entry.state == QLatin1String("unauthorized"))
                emit log(QStringLiteral("%1 is unauthorized: unlock the phone and accept the USB debugging prompt.")
                             .arg(entry.serial));
            else if (!entry.state.isEmpty())
                emit log(QStringLiteral("%1 is %2, skipped.").arg(entry.serial, entry.state));
            continue;
        }
        DiscoveredDevice d;
        d.entry = entry;
        m_online.append(d);
    }
    if (m_online.isEmpty()) {
        finish();
        return;
    }

    const QStringList keys{kModel, kManufacturer, kAndroid, kSerialNo, kBattery};
    m_pending = int(m_online.size() * keys.size());
    QPointer<Discovery> self(this);
    for (qsizetype i = 0; i < m_online.size(); ++i) {
        const QString serial = m_online.at(i).entry.serial;
        for (const QString& key : keys) {
            const QStringList args = key == kBattery
                ? QStringList{QStringLiteral("-s"), serial, QStringLiteral("shell"), QStringLiteral("dumpsys"), kBattery}
                : QStringList{QStringLiteral("-s"), serial, QStringLiteral("shell"), QStringLiteral("getprop"), key};
            m_adb->run(args, kPropertyTimeoutMs, [self, i, key](const AdbResult& r) {
                if (!self)
                    return;
                self->applyProperty(i, key, r);
                self->stepDone(&Discovery::rememberWireless);
            });
        }
    }
}

void Discovery::applyProperty(qsizetype index, const QString& key, const AdbResult& result)
{
    if (!result.ok() || index >= m_online.size())
        return;
    DiscoveredDevice& d = m_online[index];
    if (key == kBattery) {
        d.battery = adbparse::batteryLevel(result.stdOut);
        return;
    }
    const QString value = adbparse::getpropValue(result.stdOut);
    if (key == kModel)
        d.model = value;
    else if (key == kManufacturer)
        d.manufacturer = value;
    else if (key == kAndroid)
        d.android = value;
    else if (key == kSerialNo)
        d.hwSerial = value;
}

void Discovery::stepDone(void (Discovery::*next)())
{
    if (--m_pending == 0)
        QMetaObject::invokeMethod(this, next, Qt::QueuedConnection);
}

void Discovery::rememberWireless()
{
    for (DiscoveredDevice& d : m_online) {
        if (d.model.isEmpty())
            d.model = QString(d.entry.model).replace(QLatin1Char('_'), QLatin1Char(' '));

        QStringList details{d.model.isEmpty() ? QStringLiteral("unknown model") : d.model};
        if (!d.android.isEmpty())
            details << QStringLiteral("Android %1").arg(d.android);
        if (d.battery >= 0)
            details << QStringLiteral("battery %1%").arg(d.battery);
        emit log(QStringLiteral("%1: %2").arg(d.entry.serial, details.join(QStringLiteral(" · "))));

        if (!m_store || !d.entry.isWireless())
            continue;
        const QString endpoint = endpointFor(d.entry);
        if (endpoint.isEmpty()) // mDNS serial with no matching service: never record it as a USB sighting
            continue;
        const bool known = m_store->byEndpoint(endpoint).has_value()
            || (!d.hwSerial.isEmpty() && m_store->byId(d.hwSerial).has_value());
        if (!known && !m_rememberNew)
            continue;
        m_store->remember(endpoint, d.hwSerial, d.model, d.manufacturer, d.android);
    }
    finish();
}

// ip:port serials are their own endpoint; an mDNS auto-connect serial
// ("adb-XXXX-abc._adb-tls-connect._tcp") resolves through the matching `mdns services` entry.
QString Discovery::endpointFor(const adbparse::DeviceEntry& entry) const
{
    if (SessionOptions::isWirelessSerial(entry.serial))
        return entry.serial;
    for (const adbparse::MdnsService& s : m_mdns) {
        if (s.type == QLatin1String("_adb-tls-connect._tcp") && entry.serial.startsWith(s.name + QLatin1Char('.')))
            return QStringLiteral("%1:%2").arg(s.host).arg(s.port);
    }
    return {};
}

void Discovery::finish()
{
    QStringList unreachable;
    for (const QString& ep : std::as_const(m_endpoints))
        if (m_unreachable.contains(ep))
            unreachable.append(ep);
    emit log(QStringLiteral("Detect finished: %1 online, %2 unreachable").arg(m_online.size()).arg(unreachable.size()));
    m_running = false; // before emitting, so a slot may start the next pass
    emit finished(m_online, unreachable);
}

} // namespace sp
