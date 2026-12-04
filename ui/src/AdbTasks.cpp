#include "sp/ui/AdbTasks.h"

#include "sp/adb/AdbClient.h"
#include "sp/ui/AppPaths.h"
#include "sp/ui/Toast.h"

#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTimer>

#include <utility>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace sp::ui {

namespace {

constexpr int kAdbServerTimeoutMs = 10000;
constexpr int kAdbShortTimeoutMs = 5000;
constexpr int kScreencapTimeoutMs = 15000;
constexpr int kTcpipPort = 5555;

void hideConsoleWindow(QProcess* proc)
{
#ifdef Q_OS_WIN
    proc->setCreateProcessArgumentsModifier(
        [](QProcess::CreateProcessArguments* a) { a->flags |= CREATE_NO_WINDOW; });
#else
    Q_UNUSED(proc);
#endif
}

} // namespace

QString adbResultText(const AdbResult& r, int timeoutMs)
{
    if (r.failedToStart)
        return QStringLiteral("adb failed to start");
    if (r.timedOut)
        return QStringLiteral("timed out after %1 s").arg(timeoutMs / 1000);
    return r.combined();
}

AdbTasks::AdbTasks(std::function<AdbClient*()> adb, QObject* parent)
    : QObject(parent)
    , m_adb(std::move(adb))
{
}

AdbTasks::~AdbTasks()
{
    // In-flight screencaps are our children: reap them instead of letting ~QObject destroy them
    // while running ("Destroyed while process is still running"). Disconnect first: no callback.
    for (QProcess* proc : findChildren<QProcess*>(Qt::FindDirectChildrenOnly)) {
        disconnect(proc, nullptr, this, nullptr);
        if (proc->state() != QProcess::NotRunning) {
            proc->kill();
            proc->waitForFinished(2000);
        }
    }
}

void AdbTasks::restartServer(std::function<void()> done)
{
    emit log(QStringLiteral("Restarting ADB server…"));
    QPointer<AdbTasks> self(this);
    m_adb()->run({QStringLiteral("kill-server")}, kAdbServerTimeoutMs, [self, done](const AdbResult&) {
        if (!self)
            return;
        self->m_adb()->run({QStringLiteral("start-server")}, kAdbServerTimeoutMs, [self, done](const AdbResult& r) {
            if (!self)
                return;
            if (r.ok())
                emit self->log(QStringLiteral("ADB server ready."));
            else
                emit self->log(QStringLiteral("ERROR: adb start-server failed: %1").arg(adbResultText(r, kAdbServerTimeoutMs)));
            done();
        });
    });
}

void AdbTasks::enableTcpip(const QString& port)
{
    emit log(QStringLiteral("Enabling TCP/IP on port %1 (adb tcpip %1)…").arg(port));
    QPointer<AdbTasks> self(this);
    m_adb()->run({QStringLiteral("tcpip"), port}, kAdbShortTimeoutMs, [self](const AdbResult& r) {
        if (!self)
            return;
        const QString out = adbResultText(r, kAdbShortTimeoutMs);
        emit self->log(QStringLiteral("  → %1").arg(out.isEmpty() ? QStringLiteral("(done)") : out));
        QTimer::singleShot(1000, self, &AdbTasks::detectRequested);   // adbd restarts on the device
    });
}

void AdbTasks::saveScreenshot(const QString& serial, const QString& path)
{
    emit log(QStringLiteral("Capturing screenshot from %1 …").arg(serial));
    AdbClient* adb = m_adb();
    auto* proc = new QProcess(this);
    proc->setProgram(adb->program());
    proc->setArguments(adb->prefixArgs()
                       + QStringList{QStringLiteral("-s"), serial, QStringLiteral("exec-out"), QStringLiteral("screencap"),
                                     QStringLiteral("-p")});
    hideConsoleWindow(proc);
    QTimer::singleShot(kScreencapTimeoutMs, proc, [proc] { proc->kill(); });

    connect(proc, &QProcess::finished, this, [this, proc, path](int code, QProcess::ExitStatus status) {
        const QByteArray png = proc->readAllStandardOutput();
        const QString err = QString::fromUtf8(proc->readAllStandardError()).trimmed();
        proc->deleteLater();
        if (status != QProcess::NormalExit || code != 0 || !png.startsWith("\x89PNG")) {
            emit log(QStringLiteral("ERROR: screencap failed: %1")
                         .arg(!err.isEmpty() ? err : status != QProcess::NormalExit ? QStringLiteral("timed out") : QStringLiteral("no image data")));
            return;
        }
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(png) != png.size() || !file.commit()) {
            emit log(QStringLiteral("ERROR saving screenshot: %1").arg(file.errorString()));
            return;
        }
        emit log(QStringLiteral("Screenshot saved → %1  (%2 KB)").arg(paths::native(path)).arg(png.size() / 1024));
        Toast::show(QStringLiteral("Screenshot saved"), paths::native(path));
    });
    connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;   // timeouts and crashes end in finished()
        emit log(QStringLiteral("ERROR: screencap failed: adb failed to start (%1)").arg(proc->errorString()));
        proc->deleteLater();
    });
    proc->start();
}

void AdbTasks::disconnectDevice(const QString& serial)
{
    QPointer<AdbTasks> self(this);
    m_adb()->run({QStringLiteral("disconnect"), serial}, kAdbShortTimeoutMs, [self](const AdbResult& r) {
        if (!self)
            return;
        const QString out = adbResultText(r, kAdbShortTimeoutMs);
        emit self->log(QStringLiteral("  → %1").arg(out.isEmpty() ? QStringLiteral("disconnected") : out));
        emit self->detectRequested();
    });
}

void AdbTasks::switchToTcpip(const QString& usbSerial)
{
    emit log(QStringLiteral("Switching %1 to TCP/IP (adb tcpip %2)…").arg(usbSerial).arg(kTcpipPort));
    QPointer<AdbTasks> self(this);
    m_adb()->run({QStringLiteral("-s"), usbSerial, QStringLiteral("shell"), QStringLiteral("ip"), QStringLiteral("route")},
                 kAdbShortTimeoutMs, [self, usbSerial](const AdbResult& route) {
        if (!self)
            return;
        static const QRegularExpression kSrc(QStringLiteral(R"(\bsrc\s+(\d+\.\d+\.\d+\.\d+))"));
        QString ip;
        for (const QString& line : route.stdOut.split(QLatin1Char('\n'))) {
            const QRegularExpressionMatch m = kSrc.match(line);
            if (m.hasMatch() && (ip.isEmpty() || line.contains(QLatin1String("wlan"))))
                ip = m.captured(1);
        }
        self->m_adb()->run({QStringLiteral("-s"), usbSerial, QStringLiteral("tcpip"), QString::number(kTcpipPort)},
                           kAdbShortTimeoutMs, [self, ip](const AdbResult& r) {
            if (!self)
                return;
            const QString out = adbResultText(r, kAdbShortTimeoutMs);
            emit self->log(QStringLiteral("  → %1").arg(out.isEmpty() ? QStringLiteral("(done)") : out));
            if (!r.ok())
                return;
            if (ip.isEmpty()) {
                emit self->log(QStringLiteral("Could not read the device's Wi-Fi address; enter it under MANUAL CONNECTION."));
                return;
            }
            const QString endpoint = QStringLiteral("%1:%2").arg(ip).arg(kTcpipPort);
            QTimer::singleShot(2000, self, [self, endpoint] {   // adbd restarts in TCP mode first
                self->m_adb()->run({QStringLiteral("connect"), endpoint}, kAdbShortTimeoutMs, [self, endpoint](const AdbResult& c) {
                    if (!self)
                        return;
                    emit self->log(QStringLiteral("adb connect %1 → %2").arg(endpoint, adbResultText(c, kAdbShortTimeoutMs)));
                    emit self->detectRequested();
                });
            });
        });
    });
}

} // namespace sp::ui
