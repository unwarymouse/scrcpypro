#include "sp/adb/AdbParse.h"

#include <QRegularExpression>
#include <QStringList>

namespace sp::adbparse {

namespace {

QStringList lines(const QString& out)
{
    QStringList result;
    const QStringList raw = out.split(QLatin1Char('\n'));
    for (const QString& line : raw) {
        const QString t = line.trimmed();
        if (!t.isEmpty())
            result.append(t);
    }
    return result;
}

} // namespace

bool DeviceEntry::isWireless() const
{
    // ip:port / [v6]:port, or the serial adb gives mDNS auto-connected devices.
    return serial.contains(QLatin1Char(':')) || serial.contains(QLatin1String("._adb-tls-connect._tcp"));
}

QList<DeviceEntry> parseDevicesL(const QString& out)
{
    static const QRegularExpression ws(QStringLiteral("\\s+"));
    // An mDNS serial can hold a space: a renamed duplicate is "adb-XXXX-abc (2)._adb-tls-connect._tcp".
    static const QRegularExpression mdnsSerial(QStringLiteral(R"(^(\S.*?\._adb[a-z-]*\._tcp)\s+(.*)$)"));
    QList<DeviceEntry> result;
    bool headerSeen = false;
    for (const QString& line : lines(out)) {
        if (!headerSeen) {
            headerSeen = line.startsWith(QLatin1String("List of devices attached"));
            continue;
        }
        if (line.startsWith(QLatin1Char('*')))
            continue; // late daemon noise
        const QRegularExpressionMatch mdns = mdnsSerial.match(line);
        const QStringList tokens = mdns.hasMatch()
            ? QStringList{mdns.captured(1)} + mdns.captured(2).split(ws, Qt::SkipEmptyParts)
            : line.split(ws, Qt::SkipEmptyParts);
        if (tokens.size() < 2)
            continue;
        DeviceEntry entry;
        entry.serial = tokens[0];
        qsizetype i = 1;
        if (tokens[1] == QLatin1String("no") && tokens.size() > 2 && tokens[2].startsWith(QLatin1String("permissions"))) {
            entry.state = QStringLiteral("no permissions"); // "no permissions (reason...); see [url]"
            i = 3;
        } else {
            entry.state = tokens[1];
            i = 2;
        }
        for (; i < tokens.size(); ++i) {
            const QString& tok = tokens[i];
            const qsizetype colon = tok.indexOf(QLatin1Char(':'));
            if (colon <= 0)
                continue;
            const QStringView key = QStringView(tok).left(colon);
            const QString value = tok.mid(colon + 1);
            if (key == QLatin1String("product"))
                entry.product = value;
            else if (key == QLatin1String("model"))
                entry.model = value;
            else if (key == QLatin1String("device"))
                entry.device = value;
            else if (key == QLatin1String("transport_id"))
                entry.transportId = value;
        }
        result.append(entry);
    }
    return result;
}

QList<MdnsService> parseMdnsServices(const QString& out)
{
    static const QRegularExpression ws(QStringLiteral("\\s+"));
    QList<MdnsService> result;
    for (const QString& line : lines(out)) {
        QStringList fields = line.split(QLatin1Char('\t'), Qt::SkipEmptyParts);
        if (fields.size() != 3)
            fields = line.split(ws, Qt::SkipEmptyParts);
        if (fields.size() != 3 || !fields[1].trimmed().startsWith(QLatin1String("_adb")))
            continue;
        const QString endpoint = fields[2].trimmed();
        const qsizetype colon = endpoint.lastIndexOf(QLatin1Char(':'));
        if (colon <= 0)
            continue;
        bool ok = false;
        const int port = endpoint.mid(colon + 1).toInt(&ok);
        if (!ok || port <= 0 || port > 65535)
            continue;
        MdnsService service;
        service.name = fields[0].trimmed();
        service.type = fields[1].trimmed();
        service.host = endpoint.left(colon);
        service.port = port;
        result.append(service);
    }
    return result;
}

bool connectSucceeded(const QString& out)
{
    for (const QString& line : lines(out)) {
        if (line.startsWith(QLatin1String("connected to ")) || line.startsWith(QLatin1String("already connected to ")))
            return true;
    }
    return false;
}

bool pairSucceeded(const QString& out)
{
    return out.contains(QLatin1String("Successfully paired to "));
}

QString getpropValue(const QString& out)
{
    const QStringList all = lines(out);
    return all.isEmpty() ? QString() : all.first();
}

int batteryLevel(const QString& dumpsysBattery)
{
    static const QRegularExpression re(QStringLiteral("^\\s*level:\\s*(\\d+)\\s*$"),
                                       QRegularExpression::MultilineOption);
    const QRegularExpressionMatch m = re.match(dumpsysBattery);
    return m.hasMatch() ? m.captured(1).toInt() : -1;
}

QString parseWlanIp(const QString& ipOutput)
{
    // `ip addr`: "47: wlan0: <BROADCAST,...> mtu 1500 ..." starts an interface block (also "wlan0@if3:").
    static const QRegularExpression header(QStringLiteral(R"(^\d+:\s+([^:@\s]+)[@:])"));
    static const QRegularExpression inet(QStringLiteral(R"(^inet\s+(\d{1,3}(?:\.\d{1,3}){3})/)"));
    // `ip route`: "192.168.1.0/24 dev wlan0 proto kernel scope link src 192.168.1.190".
    static const QRegularExpression route(QStringLiteral(R"(\bdev\s+wlan\S*\s.*\bsrc\s+(\d{1,3}(?:\.\d{1,3}){3})\b)"));
    QString iface;
    for (const QString& line : lines(ipOutput)) {
        if (const QRegularExpressionMatch m = header.match(line); m.hasMatch()) {
            iface = m.captured(1);
            continue;
        }
        if (const QRegularExpressionMatch m = inet.match(line); m.hasMatch()) {
            // The block's interface, else the label at the end of the line ("... scope global wlan0").
            const QString label = iface.isEmpty() ? line.section(QLatin1Char(' '), -1) : iface;
            if (label.startsWith(QLatin1String("wlan")))
                return m.captured(1);
            continue;
        }
        if (const QRegularExpressionMatch m = route.match(line); m.hasMatch())
            return m.captured(1);
    }
    return {};
}

} // namespace sp::adbparse
