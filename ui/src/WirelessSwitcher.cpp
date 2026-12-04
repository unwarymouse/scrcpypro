#include "sp/ui/WirelessSwitcher.h"

#include "sp/adb/AdbClient.h"
#include "sp/adb/AdbParse.h"
#include "sp/ui/AdbTasks.h"

#include <QPointer>
#include <QTimer>

#include <utility>

namespace sp::ui {

namespace {

constexpr int kReadAddressTimeoutMs = 5000;
constexpr int kTcpipTimeoutMs = 10000;
constexpr int kConnectTimeoutMs = 5000;
constexpr int kConnectTries = 3;
constexpr int kConnectDelayMs = 1500;   // before each try: adbd restarts in TCP mode after `adb tcpip`

const QString kReadingAddress = QStringLiteral("reading the Wi-Fi address");

} // namespace

struct WirelessSwitcher::Switch {
    QPointer<AdbClient> adb;
    QString usbSerial;
    QColor color;
    quint64 token = 0;
    QString endpoint;   // <ip>:5555 once the address is known
    int connectTries = 0;
    Done done;
};

WirelessSwitcher::WirelessSwitcher(QString logPrefix, NoAddress noAddress, QObject* parent)
    : QObject(parent)
    , m_prefix(std::move(logPrefix))
    , m_noAddress(noAddress)
{
}

WirelessSwitcher::~WirelessSwitcher() = default;

void WirelessSwitcher::start(AdbClient* adb, const QString& usbSerial, const QColor& color, Done done)
{
    if (!adb || isSwitching(usbSerial))
        return;
    auto s = std::make_unique<Switch>();
    s->adb = adb;
    s->usbSerial = usbSerial;
    s->color = color;
    s->token = m_nextToken++;
    s->done = std::move(done);
    m_switches[usbSerial] = std::move(s);
    readAddress(usbSerial, false);
}

bool WirelessSwitcher::isSwitching(const QString& usbSerial) const
{
    return m_switches.count(usbSerial) > 0;
}

void WirelessSwitcher::cancelAll()
{
    m_switches.clear();   // their pending adb calls and timers find nothing; `done` never runs
}

WirelessSwitcher::Switch* WirelessSwitcher::find(const QString& usbSerial, quint64 token) const
{
    const auto it = m_switches.find(usbSerial);
    return it != m_switches.end() && it->second->token == token ? it->second.get() : nullptr;
}

// One adb step of a switch: `next` runs with its result while the switch is still the same one.
void WirelessSwitcher::run(const QString& usbSerial, const QStringList& args, int timeoutMs, Step next)
{
    const auto it = m_switches.find(usbSerial);
    if (it == m_switches.end())
        return;
    Switch* s = it->second.get();
    if (!s->adb) {
        finish(usbSerial, QStringLiteral("adb"));
        return;
    }
    QPointer<WirelessSwitcher> self(this);
    const quint64 token = s->token;
    s->adb->run(args, timeoutMs, [self, usbSerial, token, timeoutMs, next = std::move(next)](const AdbResult& r) {
        if (!self)
            return;
        if (Switch* s = self->find(usbSerial, token))
            next(*s, r, adbResultText(r, timeoutMs));
    });
}

void WirelessSwitcher::logStep(const Switch& s, const QStringList& args, const QString& result)
{
    const QString cmd = s.adb ? s.adb->displayCommand(args) : QStringLiteral("adb ") + args.join(QLatin1Char(' '));
    emit log(QStringLiteral("%1%2 → %3").arg(m_prefix, cmd, result.isEmpty() ? QStringLiteral("no output") : result),
             s.usbSerial, s.color);
}

// The Wi-Fi address first: `ip -f inet addr show wlan0`, else the src of a wlan route.
void WirelessSwitcher::readAddress(const QString& usbSerial, bool viaRoute)
{
    const QStringList args = viaRoute
        ? QStringList{QStringLiteral("-s"), usbSerial, QStringLiteral("shell"), QStringLiteral("ip"), QStringLiteral("route")}
        : QStringList{QStringLiteral("-s"), usbSerial, QStringLiteral("shell"), QStringLiteral("ip"), QStringLiteral("-f"),
                      QStringLiteral("inet"), QStringLiteral("addr"), QStringLiteral("show"), QStringLiteral("wlan0")};
    run(usbSerial, args, kReadAddressTimeoutMs, [this, usbSerial, args, viaRoute](Switch& s, const AdbResult& r, const QString& out) {
        const QString ip = r.ok() ? adbparse::parseWlanIp(r.stdOut) : QString();
        if (ip.isEmpty()) {
            const QString why = r.ok() || out.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(out.section(QLatin1Char('\n'), 0, 0));
            logStep(s, args, QStringLiteral("no Wi-Fi address") + why);
            if (!viaRoute)
                readAddress(usbSerial, true);
            else if (m_noAddress == NoAddress::StillEnableTcpip)
                tcpip(usbSerial);
            else
                finish(usbSerial, kReadingAddress);
            return;
        }
        logStep(s, args, ip);
        s.endpoint = QStringLiteral("%1:%2").arg(ip).arg(kPort);
        tcpip(usbSerial);
    });
}

void WirelessSwitcher::tcpip(const QString& usbSerial)
{
    const QStringList args{QStringLiteral("-s"), usbSerial, QStringLiteral("tcpip"), QString::number(kPort)};
    run(usbSerial, args, kTcpipTimeoutMs, [this, usbSerial, args](Switch& s, const AdbResult& r, const QString& out) {
        logStep(s, args, out);
        if (!r.ok())
            finish(usbSerial, QStringLiteral("adb tcpip %1").arg(kPort));
        else if (s.endpoint.isEmpty())
            finish(usbSerial, kReadingAddress);   // adbd listens now, but there is nowhere to connect to
        else
            connectLater(usbSerial);
    });
}

void WirelessSwitcher::connectLater(const QString& usbSerial)
{
    const auto it = m_switches.find(usbSerial);
    if (it == m_switches.end())
        return;
    const quint64 token = it->second->token;
    QTimer::singleShot(kConnectDelayMs, this, [this, usbSerial, token] {
        if (find(usbSerial, token))
            connectNow(usbSerial);
    });
}

void WirelessSwitcher::connectNow(const QString& usbSerial)
{
    const auto it = m_switches.find(usbSerial);
    if (it == m_switches.end())
        return;
    ++it->second->connectTries;
    const QStringList args{QStringLiteral("connect"), it->second->endpoint};
    run(usbSerial, args, kConnectTimeoutMs, [this, usbSerial, args](Switch& s, const AdbResult& r, const QString& out) {
        logStep(s, args, out);
        if (!r.timedOut && !r.failedToStart && adbparse::connectSucceeded(out))
            finish(usbSerial, {});
        else if (s.connectTries < kConnectTries)
            connectLater(usbSerial);
        else
            finish(usbSerial, QStringLiteral("adb connect %1").arg(s.endpoint));
    });
}

// Ends the switch: done(endpoint, ""), or done("", step) after a failed step.
void WirelessSwitcher::finish(const QString& usbSerial, const QString& failedStep)
{
    const auto it = m_switches.find(usbSerial);
    if (it == m_switches.end())
        return;
    const std::unique_ptr<Switch> s = std::move(it->second);
    m_switches.erase(it);
    if (s->done)
        s->done(failedStep.isEmpty() ? s->endpoint : QString(), failedStep);
}

} // namespace sp::ui
