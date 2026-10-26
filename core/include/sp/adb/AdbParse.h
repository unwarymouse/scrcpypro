#pragma once

#include <QList>
#include <QString>

// Parsers for adb's text output. All of them tolerate "\r\n" line endings.
namespace sp::adbparse {

struct DeviceEntry
{
    QString serial, state, product, model, device, transportId;

    bool isWireless() const; // ip:port, or an mDNS auto-connect serial (adb-XXXX._adb-tls-connect._tcp)
    bool isOnline() const { return state == "device"; }
};

// `adb devices -l`: skips everything up to "List of devices attached" (daemon-start noise).
QList<DeviceEntry> parseDevicesL(const QString& out);

struct MdnsService
{
    QString name, type, host;
    int port = 0;
};

// `adb mdns services`: lines "name<TAB>_adb-tls-connect._tcp<TAB>192.168.1.5:5555" (any _adb* type).
QList<MdnsService> parseMdnsServices(const QString& out);

bool connectSucceeded(const QString& out); // a line "connected to ..." or "already connected to ..."
bool pairSucceeded(const QString& out);    // "Successfully paired to ..."
QString getpropValue(const QString& out);  // first non-empty line, trimmed
int batteryLevel(const QString& dumpsysBattery); // "  level: 87" -> 87, -1 if absent

// The device's Wi-Fi IPv4 address: the first "inet a.b.c.d/nn" of a wlan* interface in
// `ip -f inet addr show wlan0` (or `ip addr`), or the "src a.b.c.d" of a "dev wlan*" route in
// `ip route`. "" when there is none (no Wi-Fi, an error message, only loopback/cellular addresses).
QString parseWlanIp(const QString& ipOutput);

} // namespace sp::adbparse
