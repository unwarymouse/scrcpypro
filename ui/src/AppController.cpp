#include "sp/ui/AppController.h"

#include "sp/DeviceStore.h"
#include "sp/Settings.h"
#include "sp/Version.h"
#include "sp/adb/AdbClient.h"
#include "sp/session/ExternalSession.h"
#include "sp/session/ScrcpySession.h"
#include "sp/ui/ConsoleWidget.h"
#include "sp/ui/DeviceOptionsDialog.h"
#include "sp/ui/Fonts.h"
#include "sp/ui/MainWindow.h"
#include "sp/ui/NativeSessionManager.h"
#include "sp/ui/PairDialog.h"
#include "sp/ui/SettingsDialog.h"
#include "sp/ui/Sidebar.h"
#include "sp/ui/Theme.h"
#include "sp/ui/Toast.h"
#include "sp/ui/TrayController.h"
#include "sp/video/Decoder.h"
#include "sp/video/Recorder.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTimer>

#include <algorithm>
#include <utility>
#include <vector>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace sp::ui {

namespace {

constexpr int kAdbServerTimeoutMs = 10000;
constexpr int kAdbShortTimeoutMs = 5000;
constexpr int kScreencapTimeoutMs = 15000;
constexpr int kMaxReconnects = 3;
constexpr int kReconnectDelayMs = 2000;
constexpr int kShutdownGraceMs = 4000;   // ExternalSession::stop() kills after 3 s
constexpr int kTcpipPort = 5555;

QString exeName(const QString& base)
{
#ifdef Q_OS_WIN
    return base + QStringLiteral(".exe");
#else
    return base;
#endif
}

QString native(const QString& path)
{
    return QDir::toNativeSeparators(path);
}

// "adb (C:\...\adb.exe)" for a bare program name resolved through PATH, the native path otherwise.
QString describeProgram(const QString& program)
{
    const QFileInfo fi(program);
    if (fi.isAbsolute() || program.contains(QLatin1Char('/')) || program.contains(QLatin1Char('\\')))
        return fi.exists() ? native(program) : native(program) + QStringLiteral(" (missing)");
    const QString resolved = QStandardPaths::findExecutable(program);
    return resolved.isEmpty() ? program + QStringLiteral(" (not found on PATH)")
                              : QStringLiteral("%1 (%2)").arg(program, native(resolved));
}

QString existingIn(const QString& dir, const QString& file)
{
    if (dir.isEmpty())
        return {};
    const QString path = QDir(dir).filePath(file);
    return QFileInfo(path).isFile() ? QDir::cleanPath(path) : QString();   // a same-named folder is no match
}

QString legacyDir()
{
    const QString legacy = Settings::legacySettingsPath();
    return legacy.isEmpty() ? QString() : QFileInfo(legacy).absolutePath();
}

// The bundle keeps the jar in <appDir>/scrcpy-server/ (cmake/BundleTools.cmake); the app folder itself
// is the older fallback.
QString bundledServerPath()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString versioned = QStringLiteral("scrcpy-server-v%1").arg(QLatin1String(kServerVersion));
    for (const QString& dir : {QDir(appDir).filePath(QStringLiteral("scrcpy-server")), appDir}) {
        for (const QString& name : {QStringLiteral("scrcpy-server"), versioned}) {
            const QString path = existingIn(dir, name);
            if (!path.isEmpty())
                return path;
        }
    }
    return {};
}

QString resultText(const AdbResult& r, int timeoutMs)
{
    if (r.failedToStart)
        return QStringLiteral("adb failed to start");
    if (r.timedOut)
        return QStringLiteral("timed out after %1 s").arg(timeoutMs / 1000);
    return r.combined();
}

bool sameDevice(const DeviceRecord& r, const DiscoveredDevice& d)
{
    return (!d.hwSerial.isEmpty() && d.hwSerial == r.id) || r.endpoints.contains(d.entry.serial)
        || (!r.usbSerial.isEmpty() && r.usbSerial == d.entry.serial);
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

// Moves an unreadable config file to "<name>.bad-<yyyyMMdd-HHmmss>" so no later save overwrites it.
// Returns the backup's path, "" when the rename failed.
QString moveAside(const QString& path)
{
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    QString backup = QStringLiteral("%1.bad-%2").arg(path, stamp);
    for (int n = 2; QFileInfo::exists(backup) && n < 100; ++n)
        backup = QStringLiteral("%1.bad-%2-%3").arg(path, stamp).arg(n);
    return QFile::rename(path, backup) ? backup : QString();
}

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

// One external-window session (the Python launcher's Session + its _run loop state).
struct AppController::Session {
    QString serial, ip;
    QColor color;
    SessionOptions options;
    QString recordBase;           // chosen recording file, "" = not recording
    bool wireless = false;
    bool autoReconnect = false;
    bool userStopped = false;
    int attempt = 0;
    quint64 token = 0;            // tells this session from a later one on the same serial
    QPointer<ExternalSession> proc;
};

AppController::AppController(const QString& configDir, QObject* parent)
    : QObject(parent)
    , m_configDir(configDir)
{
    const QDir dir(configDir);
    const QString settingsPath = dir.filePath(QStringLiteral("settings.json"));
    const QString storePath = dir.filePath(QStringLiteral("devices.json"));
    m_storeExisted = QFileInfo::exists(storePath);

    // An unreadable file is moved aside before anything can save over it (the user may want it back).
    const auto setAside = [this](const QString& path, const QString& fallback) {
        const QString backup = moveAside(path);
        if (backup.isEmpty()) {
            m_startupNotes << QStringLiteral("WARNING: %1 is unreadable and could not be backed up — %2.").arg(native(path), fallback);
            m_startupToasts << QStringLiteral("%1 is unreadable").arg(QFileInfo(path).fileName());
            return;
        }
        m_startupNotes << QStringLiteral("WARNING: %1 is unreadable — moved it to %2; %3.").arg(native(path), native(backup), fallback);
        m_startupToasts << QStringLiteral("%1 was unreadable — backed up to %2").arg(QFileInfo(path).fileName(), native(backup));
    };

    m_settings = std::make_unique<Settings>(settingsPath);
    if (QFileInfo::exists(settingsPath)) {
        if (!m_settings->load())
            setAside(settingsPath, QStringLiteral("using default settings"));
    } else if (const QString legacy = Settings::legacySettingsPath(); !legacy.isEmpty()) {
        // First run: carry the Python launcher's fonts, paths and window geometry over.
        QFile f(legacy);
        const QJsonDocument doc = f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()) : QJsonDocument();
        if (doc.isObject()) {
            m_settings->applyJson(doc.object());
            m_settings->save();
            m_startupNotes << QStringLiteral("Imported settings from %1").arg(native(legacy));
        }
    }
    m_store = std::make_unique<DeviceStore>(storePath);
    if (!m_store->load())
        setAside(storePath, QStringLiteral("starting with no remembered devices"));
    m_adbOverrideInUse = m_settings->adbPathOverride;

    m_fonts = std::make_unique<Fonts>();
    m_fonts->apply(*m_settings);
    m_window = std::make_unique<MainWindow>(m_settings.get(), m_fonts.get());
    m_tray = new TrayController(m_window.get(), this);
    m_native = std::make_unique<NativeSessionManager>(m_window.get(), m_fonts.get());
    m_native->setScreenshotDir(m_settings->screenshotDir);
    m_native->setRecordDir(recordDir());
    m_native->setShowStats(m_settings->showStats);
    connect(m_native.get(), &NativeSessionManager::showStatsChanged, this, [this](bool on) {
        m_settings->showStats = on;
        m_settings->save();
    });
    connect(m_native.get(), &NativeSessionManager::log, this,
            [this](const QString& line, const QString& prefix, const QColor& color) { log(line, prefix, color); });
    connect(m_native.get(), &NativeSessionManager::firstStreaming, this, &AppController::onNativeStreaming);
    connect(m_native.get(), &NativeSessionManager::changed, this, [this] {
        updateTitle();
        rebuildRows();
    });
    connect(m_native.get(), &NativeSessionManager::ended, this, [this](const QString& serial) {
        afterSessionEnded(SessionOptions::isWirelessSerial(serial) ? serial.section(QLatin1Char(':'), 0, 0) : serial);
    });

    Sidebar* sidebar = m_window->sidebar();
    sidebar->setOptions(m_settings->defaultOptions);
    sidebar->setForceWireless(m_settings->forceWirelessAdb);
    m_window->console()->applyLogStyle(*m_settings);
    m_tray->setAutoMinimize(m_settings->minimizeToTray);

    connect(sidebar, &Sidebar::detectRequested, this, &AppController::detect);
    connect(sidebar, &Sidebar::connectRequested, this, &AppController::connectTo);
    connect(sidebar, &Sidebar::deviceAction, this, &AppController::onDeviceAction);
    connect(sidebar, &Sidebar::screenshotRequested, this, &AppController::takeAdbScreenshot);
    connect(sidebar, &Sidebar::pairRequested, this, &AppController::openPairDialog);
    connect(sidebar, &Sidebar::optionsChanged, this, [this](const SessionOptions& options) {
        m_settings->defaultOptions = options;
        m_settings->save();
    });
    connect(sidebar, &Sidebar::forceWirelessChanged, this, [this](bool on) {
        m_settings->forceWirelessAdb = on;
        m_settings->save();
    });

    connect(m_window.get(), &MainWindow::settingsRequested, this, &AppController::openSettings);
    connect(m_window.get(), &MainWindow::quitRequested, this, &AppController::shutdown);
    connect(m_window.get(), &MainWindow::tabCloseRequested, this, [this](int index) {
        // The tab's close button and Ctrl+W: a user stop; the tab goes once the session has stopped.
        const QString serial = m_native->serialOfTab(m_window->tabs()->widget(index));
        if (!serial.isEmpty())
            disconnectSession(serial);
    });
    connect(m_tray, &TrayController::quitRequested, m_window.get(), &QWidget::close);
    connect(m_settings.get(), &Settings::changed, this, &AppController::applySettings);
}

AppController::~AppController()
{
    m_shuttingDown = m_shutdownDone = true;
    // In-flight screencaps are our children: reap them instead of letting ~QObject destroy them
    // while running ("Destroyed while process is still running"). Disconnect first: no callback.
    for (QProcess* proc : findChildren<QProcess*>(Qt::FindDirectChildrenOnly)) {
        disconnect(proc, nullptr, this, nullptr);
        if (proc->state() != QProcess::NotRunning) {
            proc->kill();
            proc->waitForFinished(2000);
        }
    }
    disconnect(m_native.get(), nullptr, this, nullptr);
    m_native.reset();   // deletes the tabs, then stops their sessions (bounded)
    for (auto& [serial, s] : m_sessions) {
        if (s->proc) {
            disconnect(s->proc, nullptr, this, nullptr);
            delete s->proc;   // kills a still-running scrcpy
        }
    }
    m_sessions.clear();
    m_window.reset();
}

void AppController::setAdbClient(AdbClient* adb)
{
    m_adb = adb;
    m_ownedAdb.reset();
    m_discovery.reset();   // Discovery is bound to one AdbClient
}

void AppController::setExternalPrefixArgsForTests(const QStringList& prefixArgs)
{
    m_externalPrefix = prefixArgs;
}

void AppController::setRecordPathPicker(std::function<QString(const QString& suggested)> picker)
{
    m_recordPathPicker = std::move(picker);
    m_native->setRecordPathPicker(m_recordPathPicker);
}

QString AppController::recordDir() const
{
    return m_settings->recordDir.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::MoviesLocation)
                                           : m_settings->recordDir;
}

// The file for a connect with recording on, asked up front (the external path: scrcpy's --record).
QString AppController::pickRecordPath(const QString& serial)
{
    const QString suggested = Recorder::suggestedName(recordDir(), serial, Recorder::Container::Mkv);   // as the tabs
    return m_recordPathPicker ? m_recordPathPicker(suggested)
                              : QFileDialog::getSaveFileName(m_window.get(), QStringLiteral("Record scrcpy session to…"),
                                                             suggested,
                                                             QStringLiteral("Matroska video (*.mkv);;MP4 video (*.mp4)"));
}

void AppController::setServerJarPathForTests(const QString& path)
{
    m_serverJarForTests = path;
}

void AppController::setNativePortRangeForTests(int first, int last)
{
    m_native->setPortRange(first, last);
}

MainWindow* AppController::window()
{
    return m_window.get();
}

Settings* AppController::settings()
{
    return m_settings.get();
}

DeviceStore* AppController::store()
{
    return m_store.get();
}

bool AppController::hasSession(const QString& serial) const
{
    return m_sessions.count(serial) > 0 || m_native->has(serial);
}

int AppController::sessionCount() const
{
    return int(m_sessions.size()) + m_native->count();
}

AdbClient* AppController::adb()
{
    if (!m_adb) {
        QString program = m_settings->adbPathOverride.trimmed();
        if (program.isEmpty()) {
            program = AdbClient::locateBundledAdb();
            // Not bundled and not on PATH: the Python launcher's rule, adb next to scrcpy (or in the
            // legacy launcher's D:\apps\scrcpy folder).
            if (program == QLatin1String("adb") && QStandardPaths::findExecutable(program).isEmpty()) {
                const QFileInfo scrcpy(scrcpyPath());
                const QString scrcpyDir = scrcpy.isAbsolute() ? scrcpy.absolutePath() : QString();
                for (const QString& dir : {scrcpyDir, legacyDir()}) {
                    const QString found = existingIn(dir, exeName(QStringLiteral("adb")));
                    if (!found.isEmpty()) {
                        program = found;
                        break;
                    }
                }
            }
        }
        m_ownedAdb = std::make_unique<AdbClient>(program);
        m_adb = m_ownedAdb.get();
    }
    return m_adb;
}

Discovery* AppController::discovery()
{
    if (!m_discovery) {
        m_discovery = std::make_unique<Discovery>(adb(), m_store.get());
        connect(m_discovery.get(), &Discovery::log, this, [this](const QString& line) { log(line); });
        connect(m_discovery.get(), &Discovery::finished, this, &AppController::onDiscoveryFinished);
    }
    return m_discovery.get();
}

void AppController::log(const QString& text, const QString& prefix, const QColor& color)
{
    m_window->console()->append(text, prefix, color);
}

QString AppController::scrcpyPath() const
{
    const QString override = m_settings->scrcpyPathOverride.trimmed();
    if (!override.isEmpty())
        return override;
    // Next to the exe (the bundle), else the legacy launcher's folder (D:\apps\scrcpy).
    for (const QString& dir : {QCoreApplication::applicationDirPath(), legacyDir()}) {
        const QString found = existingIn(dir, exeName(QStringLiteral("scrcpy")));
        if (!found.isEmpty())
            return found;
    }
    return QStringLiteral("scrcpy");
}

// ── startup / shutdown ───────────────────────────────────────────────────────

void AppController::startup()
{
    m_window->show();
    m_startupDiscovery = true;   // the first Detect pass to end auto-mirrors
    logPaths();
    for (const QString& note : std::as_const(m_startupNotes))
        log(note);
    m_startupNotes.clear();
    for (const QString& text : std::as_const(m_startupToasts))
        Toast::show(QStringLiteral("Config file unreadable"), text, 8000);
    m_startupToasts.clear();
    importLegacyDevices();
    if (m_settings->restartAdbOnLaunch)
        restartAdbServer();
    else
        detect();
}

void AppController::logPaths()
{
    log(QStringLiteral("Using adb: %1").arg(describeProgram(adb()->program())));
    log(QStringLiteral("Using scrcpy: %1").arg(describeProgram(scrcpyPath())));
    const QString server = bundledServerPath();
    log(server.isEmpty() ? QStringLiteral("Using server: scrcpy-server not bundled next to the app (needed for in-app tabs)")
                         : QStringLiteral("Using server: %1").arg(native(server)));
    log(QStringLiteral("In-app decoders: %1").arg(Decoder::capabilities()));   // the bundle's FFmpeg build
    log(QStringLiteral("Config: %1").arg(native(QDir(m_configDir).absolutePath())));
}

void AppController::importLegacyDevices()
{
    if (m_storeExisted)
        return;
    m_storeExisted = true;   // once per run, even if the save below fails
    const QString legacy = Settings::legacySettingsPath();
    if (legacy.isEmpty())
        return;
    const int added = m_store->importLegacy(legacy);
    m_store->save();
    log(QStringLiteral("Imported %1 known device(s) from %2").arg(added).arg(native(legacy)));
}

// Port of _restart_adb_server: a fresh server so wireless devices are reachable right after a
// reboot. kill-server's result does not matter (no server running is fine).
void AppController::restartAdbServer()
{
    log(QStringLiteral("Restarting ADB server…"));
    m_window->sidebar()->setScanning(true);   // Detect follows; Discovery's finish clears it
    QPointer<AppController> self(this);
    adb()->run({QStringLiteral("kill-server")}, kAdbServerTimeoutMs, [self](const AdbResult&) {
        if (!self)
            return;
        self->adb()->run({QStringLiteral("start-server")}, kAdbServerTimeoutMs, [self](const AdbResult& r) {
            if (!self)
                return;
            if (r.ok())
                self->log(QStringLiteral("ADB server ready."));
            else
                self->log(QStringLiteral("ERROR: adb start-server failed: %1").arg(resultText(r, kAdbServerTimeoutMs)));
            self->enableTcpipForLastDevice();
        });
    });
}

// With "force wireless" on, put the USB-attached device back into TCP/IP mode on the port of the
// most recently seen device (only USB devices are attached right after the restart).
void AppController::enableTcpipForLastDevice()
{
    QString port;
    if (m_settings->forceWirelessAdb) {
        for (const DeviceRecord& r : m_store->devices()) {
            const auto it = std::find_if(r.endpoints.cbegin(), r.endpoints.cend(), SessionOptions::isWirelessSerial);
            if (it != r.endpoints.cend()) {
                port = it->section(QLatin1Char(':'), -1);
                break;
            }
        }
    }
    if (port.isEmpty()) {
        detect();
        return;
    }
    log(QStringLiteral("Enabling TCP/IP on port %1 (adb tcpip %1)…").arg(port));
    QPointer<AppController> self(this);
    adb()->run({QStringLiteral("tcpip"), port}, kAdbShortTimeoutMs, [self](const AdbResult& r) {
        if (!self)
            return;
        const QString out = resultText(r, kAdbShortTimeoutMs);
        self->log(QStringLiteral("  → %1").arg(out.isEmpty() ? QStringLiteral("(done)") : out));
        QTimer::singleShot(1000, self, &AppController::detect);   // adbd restarts on the device
    });
}

void AppController::shutdown()
{
    if (m_shuttingDown)
        return;
    m_shuttingDown = true;
    m_tray->hide();

    Sidebar* sidebar = m_window->sidebar();
    m_settings->defaultOptions = sidebar->options();
    m_settings->forceWirelessAdb = sidebar->forceWireless();
    m_settings->save();
    m_store->save();

    std::vector<QString> idle;
    for (auto& [serial, s] : m_sessions) {
        s->userStopped = true;   // no reconnect on the way out
        if (s->proc && s->proc->isRunning())
            s->proc->stop();     // graceful first, so a recording is finalised
        else
            idle.push_back(serial);
    }
    for (const QString& serial : idle)
        endSession(serial);
    m_native->stopAll();   // user stops: no reconnect; each one ends (and is removed) asynchronously

    if (sessionCount() == 0)
        finishShutdown();
    else
        QTimer::singleShot(kShutdownGraceMs, this, &AppController::finishShutdown);
}

void AppController::finishShutdown()
{
    if (m_shutdownDone)
        return;
    m_shutdownDone = true;
    emit shutdownFinished();
}

// ── settings ─────────────────────────────────────────────────────────────────

void AppController::openSettings()
{
    if (m_settingsDialog) {
        m_settingsDialog->raise();
        m_settingsDialog->activateWindow();
        return;
    }
    auto* dialog = new SettingsDialog(m_settings.get(), m_fonts.get(), m_window.get());
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &SettingsDialog::previewChanged, this,
            [this](const Settings& candidate) { m_window->console()->applyLogStyle(candidate); });
    m_settingsDialog = dialog;
    dialog->show();
}

void AppController::applySettings()
{
    m_fonts->apply(*m_settings);
    m_window->console()->applyLogStyle(*m_settings);
    m_tray->setAutoMinimize(m_settings->minimizeToTray);
    m_native->setScreenshotDir(m_settings->screenshotDir);
    m_native->setRecordDir(recordDir());
    if (m_settings->adbPathOverride != m_adbOverrideInUse && m_ownedAdb) {
        m_adbOverrideInUse = m_settings->adbPathOverride;
        log(QStringLiteral("The adb path change takes effect the next time scrcpy pro starts."));
    }
}

// ── pairing ──────────────────────────────────────────────────────────────────

void AppController::openPairDialog()
{
    if (m_pairDialog) {
        m_pairDialog->raise();
        m_pairDialog->activateWindow();
        return;
    }
    auto* dialog = new PairDialog(adb(), m_window.get());
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &PairDialog::log, this, [this](const QString& line) { log(line); });
    connect(dialog, &PairDialog::paired, this, &AppController::onPaired);
    m_pairDialog = dialog;
    dialog->show();
}

// A paired device is remembered at once (unlike a Detect sighting): pairing is an explicit
// "I want this phone", and its endpoint then auto-connects on the next startup.
void AppController::onPaired(const QString& endpoint)
{
    if (m_shuttingDown)
        return;
    m_store->remember(endpoint);
    if (m_store->save())
        log(QStringLiteral("Paired %1; saved for auto-connect on next startup.").arg(endpoint), endpoint);
    else
        log(QStringLiteral("ERROR: could not save %1").arg(native(m_store->filePath())));
    Toast::show(QStringLiteral("Paired"), QStringLiteral("%1 is paired and connected").arg(endpoint));
    rebuildRows();   // the row shows now even if a Detect pass is already running
    if (discovery()->isRunning())
        m_detectAgain = true;   // that pass took its endpoint list before this one was remembered
    else
        detect();
}

// ── detect / rows ────────────────────────────────────────────────────────────

void AppController::detect()
{
    if (m_shuttingDown || discovery()->isRunning())
        return;
    m_window->sidebar()->setScanning(true);
    if (sessionCount() == 0)
        m_window->setStatus(QStringLiteral("scanning…"), QColor(theme::kAccent));
    discovery()->run();
}

void AppController::onDiscoveryFinished(const QList<DiscoveredDevice>& online, const QStringList& unreachable)
{
    m_online = online;
    m_unreachable = unreachable;
    m_window->sidebar()->setScanning(false);
    if (!m_store->save())
        log(QStringLiteral("ERROR: could not save %1").arg(native(m_store->filePath())));
    rebuildRows();

    QStringList serials;
    for (const DiscoveredDevice& d : online)
        serials << d.entry.serial;
    if (!serials.isEmpty())
        log(QStringLiteral("Found: %1").arg(serials.join(QStringLiteral(", "))));
    if (sessionCount() == 0) {
        if (online.isEmpty())
            m_window->setStatus(QStringLiteral("no devices found"), QColor(theme::kMuted));
        else
            m_window->setStatus(QStringLiteral("%1 device(s) found").arg(online.size()), QColor(theme::kAccent));
    }
    if (std::exchange(m_startupDiscovery, false))
        autoMirrorOnStartup();
    emit detectFinished();
    if (m_detectAgain) {
        m_detectAgain = false;
        detect();   // Discovery is idle again before it emits finished()
    }
}

// Every remembered device (offline ones muted, unreachable endpoints marked) merged with the
// online devices of the last Detect pass; online devices nobody remembers (USB) come last.
void AppController::rebuildRows()
{
    QList<SidebarDevice> rows;
    QList<bool> claimed(m_online.size(), false);

    const auto markSession = [this](SidebarDevice& d, const QStringList& serials) {
        for (const QString& serial : serials) {
            if (!serial.isEmpty() && m_native->has(serial)) {
                // A tab that ended in an error stays open for Retry, but the device is not connected.
                d.connected = m_native->session(serial)->state() != ScrcpySession::State::Stopped;
                d.sessionColor = m_native->color(serial);
                return;
            }
            const auto it = m_sessions.find(serial);
            if (!serial.isEmpty() && it != m_sessions.end()) {
                d.connected = true;
                d.sessionColor = it->second->color;
                return;
            }
        }
    };

    for (const DeviceRecord& r : m_store->devices()) {
        SidebarDevice d;
        d.id = r.id;
        d.title = r.displayName();
        qsizetype match = -1;
        for (qsizetype i = 0; i < m_online.size(); ++i) {
            if (claimed.at(i) || !sameDevice(r, m_online.at(i)))
                continue;
            claimed[i] = true;   // a device online over USB and Wi-Fi is still one row
            if (match < 0 || (m_online.at(i).entry.isWireless() && !m_online.at(match).entry.isWireless()))
                match = i;
        }
        if (match >= 0) {
            const DiscoveredDevice& o = m_online.at(match);
            const QString serial = o.entry.serial;
            QString where = serial;
            if (!SessionOptions::isWirelessSerial(serial))
                where = o.entry.isWireless() && !r.endpoints.isEmpty() ? r.endpoints.first() : QStringLiteral("USB %1").arg(serial);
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
        markSession(d, QStringList{d.serialOrEndpoint} + r.endpoints + QStringList{r.usbSerial});
        rows << d;
    }

    for (qsizetype i = 0; i < m_online.size(); ++i) {
        if (claimed.at(i))
            continue;
        const DiscoveredDevice& o = m_online.at(i);
        SidebarDevice d;
        d.id = o.entry.serial;
        d.title = o.model.isEmpty() ? o.entry.serial : o.model;
        d.serialOrEndpoint = o.entry.serial;
        d.online = true;
        const QString where = SessionOptions::isWirelessSerial(o.entry.serial) || o.entry.isWireless()
            ? o.entry.serial
            : QStringLiteral("USB %1").arg(o.entry.serial);
        d.subtitle = (QStringList{where} + detailParts(o)).join(QStringLiteral(" · "));
        markSession(d, {o.entry.serial});
        rows << d;
    }
    m_window->sidebar()->setDevices(rows);
}

// A store id -> the serial it is online under (wireless preferred), else its first endpoint;
// anything else (an adb serial, a typed ip:port) is taken as it is.
QString AppController::serialFor(const QString& idOrSerial) const
{
    const QString key = idOrSerial.trimmed();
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

const DiscoveredDevice* AppController::onlineDevice(const QString& serial) const
{
    for (const DiscoveredDevice& d : m_online)
        if (d.entry.serial == serial)
            return &d;
    return nullptr;
}

QString AppController::existingSessionKey(const QString& idOrSerial) const
{
    const QString key = idOrSerial.trimmed();
    QStringList keys{key, serialFor(key)};
    std::optional<DeviceRecord> r = m_store->byId(key);
    if (!r)
        r = m_store->byEndpoint(key);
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
    for (const QString& k : std::as_const(keys))
        if (!k.isEmpty() && (m_sessions.count(k) > 0 || m_native->has(k)))
            return k;
    return {};
}

// The adb that external scrcpy windows get through env ADB: ours, as an absolute path ("" = unresolvable,
// scrcpy then uses its own lookup).
QString AppController::adbPathForScrcpy()
{
    const QString program = adb()->program();
    const QFileInfo fi(program);
    if (fi.isAbsolute())
        return fi.isFile() ? native(fi.absoluteFilePath()) : QString();
    return native(QStandardPaths::findExecutable(program));
}

// The sidebar's options with the remembered device's sparse override on top.
SessionOptions AppController::optionsFor(const QString& idOrSerial, const QString& serial) const
{
    std::optional<DeviceRecord> r = m_store->byId(idOrSerial.trimmed());
    if (!r)
        r = m_store->byEndpoint(serial);
    if (!r) {
        if (const DiscoveredDevice* d = onlineDevice(serial); d && !d->hwSerial.isEmpty())
            r = m_store->byId(d->hwSerial);
    }
    const SessionOptions base = m_window->sidebar()->options();
    return r ? SessionOptions::fromJson(r->optionsOverride, base) : base;
}

void AppController::onDeviceAction(const QString& id, const QString& action)
{
    if (action == QLatin1String("connect"))
        connectTo(id, false);
    else if (action == QLatin1String("connectExternal"))
        connectTo(id, true);
    else if (action == QLatin1String("disconnect"))
        disconnectSession(id);
    else if (action == QLatin1String("rename"))
        renameDevice(id);
    else if (action == QLatin1String("screenshot"))
        takeAdbScreenshot(id);
    else if (action == QLatin1String("copyConnect"))
        copyConnectCommand(id);
    else if (action == QLatin1String("tcpip"))
        switchToTcpip(id);
    else if (action == QLatin1String("disconnectAdb"))
        disconnectAdb(id);
    else if (action == QLatin1String("forget"))
        forgetDevice(id);
    else if (action == QLatin1String("options"))
        openDeviceOptions(id);
}

// Startup only (never a later Detect): one native tab per online remembered device with autoMirror,
// in store order, unless it already has a session.
void AppController::autoMirrorOnStartup()
{
    for (const DeviceRecord& r : m_store->devices()) {   // a copy: connectTo() rebuilds rows and may save
        if (m_shuttingDown)
            return;
        if (!r.autoMirror)
            continue;
        const bool online = std::any_of(m_online.cbegin(), m_online.cend(),
                                        [&r](const DiscoveredDevice& d) { return sameDevice(r, d); });
        if (!online || !existingSessionKey(r.id).isEmpty())
            continue;
        log(QStringLiteral("Auto-mirroring %1").arg(r.displayName()));
        connectTo(r.id, false);
    }
}

// ── per-device options ───────────────────────────────────────────────────────

void AppController::openDeviceOptions(const QString& id)
{
    if (m_shuttingDown)
        return;
    if (m_deviceOptionsDialog) {
        m_deviceOptionsDialog->raise();
        m_deviceOptionsDialog->activateWindow();
        return;
    }
    std::optional<DeviceRecord> r = m_store->byId(id);
    if (!r)
        r = m_store->byEndpoint(id);
    if (!r) {
        log(QStringLiteral("%1 is not remembered yet; connect to it once to give it its own options.").arg(id));
        return;
    }
    auto* dialog = new DeviceOptionsDialog(*r, m_window->sidebar()->options(), m_fonts.get(), m_window.get());
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    const QString recordId = r->id;
    connect(dialog, &QDialog::accepted, this, [this, dialog, recordId] { applyDeviceOptions(recordId, dialog->result()); });
    m_deviceOptionsDialog = dialog;
    dialog->show();
}

// The dialog's fields go onto the record as it is now: a Detect pass may have refreshed it (endpoints,
// last seen) or merged it into its hardware-serial record while the dialog was open.
void AppController::applyDeviceOptions(const QString& id, const DeviceRecord& edited)
{
    std::optional<DeviceRecord> current = m_store->byId(id);
    for (qsizetype i = 0; !current && i < edited.endpoints.size(); ++i)
        current = m_store->byEndpoint(edited.endpoints.at(i));
    if (!current) {
        log(QStringLiteral("%1 was forgotten while its options were open; nothing saved.").arg(edited.displayName()));
        return;
    }
    current->nickname = edited.nickname;
    current->autoConnect = edited.autoConnect;
    current->autoMirror = edited.autoMirror;
    current->optionsOverride = edited.optionsOverride;
    m_store->upsert(*current);
    if (m_store->save())
        log(QStringLiteral("Saved the options of %1.").arg(current->displayName()));
    else
        log(QStringLiteral("ERROR: could not save %1").arg(native(m_store->filePath())));
    rebuildRows();
}

// ── sessions (external window) ───────────────────────────────────────────────

void AppController::connectTo(const QString& idOrEndpoint, bool external)
{
    if (m_shuttingDown)
        return;
    const QString serial = serialFor(idOrEndpoint);
    if (serial.isEmpty()) {
        log(QStringLiteral("ERROR: No device selected and no IP entered."));
        return;
    }
    // One session per device, whichever of its serials (USB, any endpoint) the session runs under.
    const QString existing = existingSessionKey(idOrEndpoint);
    if (!external && m_native->has(existing) && m_native->session(existing)->state() == ScrcpySession::State::Stopped) {
        log(QStringLiteral("Retrying %1…").arg(existing));   // its tab shows an error: start it again
        m_native->retry(existing);
        return;
    }
    if (!existing.isEmpty()) {
        log(QStringLiteral("Already connected to %1.").arg(existing));
        return;
    }
    if (m_native->isSwitching(serial)) {   // a Force Wireless switch of this device is running
        log(QStringLiteral("Force Wireless: %1 is already switching to Wi-Fi.").arg(serial));
        return;
    }
    if (!external) {
        connectNative(idOrEndpoint, serial);
        return;
    }

    const SessionOptions options = optionsFor(idOrEndpoint, serial);
    const bool wireless = SessionOptions::isWirelessSerial(serial);
    const QString ip = wireless ? serial.section(QLatin1Char(':'), 0, 0) : serial;

    // Recording: pick the file up front (cancelling aborts the connect).
    QString recordBase;
    if (options.recordEnabled) {
        recordBase = pickRecordPath(serial);
        if (m_shuttingDown)
            return;   // the app was closed while the dialog was open
        if (recordBase.isEmpty()) {
            log(QStringLiteral("Recording cancelled — connect aborted."));
            return;
        }
    }

    auto session = std::make_unique<Session>();
    Session* s = session.get();
    s->serial = serial;
    s->ip = ip;
    const QStringList colors = theme::sessionColors();
    s->color = QColor(colors.at(m_colorIndex++ % colors.size()));
    s->options = options;
    s->recordBase = recordBase;
    s->wireless = wireless;
    s->autoReconnect = options.autoReconnect && wireless;
    s->token = m_nextToken++;
    m_sessions[serial] = std::move(session);

    logDeviceInfo(serial, s->color);
    if (!recordBase.isEmpty())
        log(QStringLiteral("Recording → %1  (close the scrcpy window to finalise)").arg(native(recordBase)), serial, s->color);
    m_window->setStatus(QStringLiteral("connecting → %1").arg(ip), QColor(theme::kAccent));
    updateTitle();
    rebuildRows();
    launch(serial, s->token);
}

void AppController::logDeviceInfo(const QString& serial, const QColor& color)
{
    const DiscoveredDevice* d = onlineDevice(serial);
    if (!d)
        return;
    QStringList parts;
    for (const QString& part : {d->manufacturer, d->model})
        if (!part.isEmpty())
            parts << part;
    if (!d->android.isEmpty())
        parts << QStringLiteral("Android %1").arg(d->android);
    if (d->battery >= 0)
        parts << QStringLiteral("\U0001F50B %1%").arg(d->battery);
    if (!parts.isEmpty())
        log(QStringLiteral("  ") + parts.join(QStringLiteral(" · ")), serial, color);
}

// ── sessions (native tabs) ───────────────────────────────────────────────────

void AppController::connectNative(const QString& idOrEndpoint, const QString& serial)
{
    SessionOptions options = optionsFor(idOrEndpoint, serial);
    if (options.codec == SessionOptions::Codec::AV1) {
        // The in-app decoder path is H.264/H.265 only for now; refuse instead of a tab that never shows a frame.
        const QString text = QStringLiteral("AV1 is not supported in in-app tabs yet — pick H.264/H.265 or use an external window");
        log(QStringLiteral("ERROR: %1 (%2 not connected).").arg(text, serial));
        if (!m_shuttingDown)
            Toast::show(QStringLiteral("Not connected"), text, 6000);
        return;
    }
    // Recording: pick the file up front (cancelling aborts the connect); it starts at the first packet.
    QString recordPath;
    if (options.recordEnabled) {
        recordPath = pickRecordPath(serial);
        if (m_shuttingDown)
            return;   // the app was closed while the dialog was open
        if (recordPath.isEmpty()) {
            log(QStringLiteral("Recording cancelled — connect aborted."));
            return;
        }
    }
    const QStringList colors = theme::sessionColors();
    const QColor color(colors.at(m_colorIndex % colors.size()));

    // Force Wireless: a USB serial goes over Wi-Fi (the device's own Wi-Fi transport if it is online,
    // else adb tcpip + connect first), so the cable is free; any failure mirrors over USB.
    if (m_settings->forceWirelessAdb && !SessionOptions::isWirelessSerial(serial)) {
        if (const QString wireless = onlineWirelessSerial(serial); !wireless.isEmpty()) {
            log(QStringLiteral("Force Wireless: %1 is online over Wi-Fi as %2.").arg(serial, wireless), serial, color);
            if (openNative(idOrEndpoint, wireless, serial, options, recordPath, color))
                ++m_colorIndex;
            return;
        }
        ++m_colorIndex;   // reserved for the tab, whichever serial it opens on
        QPointer<AppController> self(this);
        m_native->switchToWireless(adb(), serial, color,
                                   [self, idOrEndpoint, serial, options, recordPath, color](const QString& endpoint) {
            if (!self || self->m_shuttingDown)
                return;
            if (!endpoint.isEmpty())
                self->rememberSwitchedEndpoint(serial, endpoint, color);
            self->openNative(idOrEndpoint, endpoint.isEmpty() ? serial : endpoint, serial, options, recordPath, color);
        });
        return;
    }
    if (openNative(idOrEndpoint, serial, serial, options, recordPath, color))
        ++m_colorIndex;
}

// Opens the tab on `serial`; `infoSerial` is the online serial the device details come from
// (the USB serial after a Force Wireless switch, whose endpoint Discovery has not seen yet).
bool AppController::openNative(const QString& idOrEndpoint, const QString& serial, const QString& infoSerial,
                               const SessionOptions& options, const QString& recordPath, const QColor& color)
{
    const QString jar = m_serverJarForTests.isEmpty() ? bundledServerPath() : m_serverJarForTests;
    QString title = nativeTitle(idOrEndpoint, serial);
    if (title == serial && serial != infoSerial)
        title = nativeTitle(idOrEndpoint, infoSerial);
    if (!m_native->open(adb(), serial, options, jar, title, color, recordPath))
        return false;   // logged
    logDeviceInfo(onlineDevice(serial) ? serial : infoSerial, color);
    if (!recordPath.isEmpty())
        log(QStringLiteral("Recording → %1  (a new file after each reconnect)").arg(native(recordPath)),
            serial, color);
    updateTitle();
    rebuildRows();
    return true;
}

// After a Force Wireless switch: the device (hw serial from Discovery, else the USB serial) keeps
// its USB serial and gains the endpoint, so its row, options and title follow the Wi-Fi session.
void AppController::rememberSwitchedEndpoint(const QString& usbSerial, const QString& endpoint, const QColor& color)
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
    log(QStringLiteral("Saved %1 for auto-connect on next startup.").arg(endpoint), usbSerial, color);
}

// A device online over USB whose Wi-Fi transport is online too: that serial ("" = none).
QString AppController::onlineWirelessSerial(const QString& usbSerial) const
{
    const DiscoveredDevice* usb = onlineDevice(usbSerial);
    const QString hw = usb && !usb->hwSerial.isEmpty() ? usb->hwSerial : usbSerial;
    const std::optional<DeviceRecord> r = m_store->byId(hw);
    for (const DiscoveredDevice& d : m_online)
        if (d.entry.isWireless() && ((!d.hwSerial.isEmpty() && d.hwSerial == hw) || (r && sameDevice(*r, d))))
            return d.entry.serial;
    return {};
}

// The tab title: the remembered device's nickname or model, else the online model, else the serial.
QString AppController::nativeTitle(const QString& idOrEndpoint, const QString& serial) const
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

void AppController::onNativeStreaming(const QString& serial)
{
    rememberOnConnect(serial, m_native->color(serial));
    if (!m_shuttingDown)
        Toast::show(QStringLiteral("Connected"), QStringLiteral("mirroring %1").arg(serial));
    updateTitle();
    rebuildRows();
}

// Detect only refreshes devices the store knows; a new one is remembered once the user has
// connected to it (the Python launcher's known_devices rule), so Forget sticks.
void AppController::rememberOnConnect(const QString& serial, const QColor& color)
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
        return;
    }
    m_store->remember(wireless ? serial : QString(), hw, d ? d->model : QString(), d ? d->manufacturer : QString(),
                      d ? d->android : QString());
    m_store->save();
    log(wireless ? QStringLiteral("Saved %1 for auto-connect on next startup.").arg(serial)
                 : QStringLiteral("Remembered %1.").arg(serial),
        serial, color);
}

AppController::Session* AppController::liveSession(const QString& serial, quint64 token)
{
    const auto it = m_sessions.find(serial);
    return it != m_sessions.end() && it->second->token == token ? it->second.get() : nullptr;
}

// One attempt: (re)establish the adb connection of a wireless device, then start scrcpy.
void AppController::launch(const QString& serial, quint64 token)
{
    Session* s = liveSession(serial, token);
    if (!s)
        return;
    if (s->userStopped) {
        endSession(serial);
        return;
    }
    if (!s->wireless) {
        startProcess(s);
        return;
    }
    QPointer<AppController> self(this);
    adb()->run({QStringLiteral("connect"), serial}, kAdbShortTimeoutMs, [self, serial, token](const AdbResult& r) {
        if (!self)
            return;
        Session* s = self->liveSession(serial, token);
        if (!s)
            return;
        const QString out = resultText(r, kAdbShortTimeoutMs);
        self->log(QStringLiteral("adb connect %1 → %2").arg(serial, out.isEmpty() ? QStringLiteral("no output") : out),
                  serial, s->color);
        if (s->userStopped)
            self->endSession(serial);
        else
            self->startProcess(s);
    });
}

void AppController::startProcess(Session* s)
{
    SessionOptions options = s->options;
    options.recordEnabled = !s->recordBase.isEmpty();
    options.recordPath = Recorder::pathForAttempt(s->recordBase, s->attempt);
    if (options.recordEnabled && s->attempt > 0)
        log(QStringLiteral("Recording (reconnect #%1) → %2").arg(s->attempt).arg(native(options.recordPath)), s->serial, s->color);

    auto* proc = new ExternalSession(scrcpyPath(), s->serial, options, m_settings->forceWirelessAdb, this);
    proc->setPrefixArgs(m_externalPrefix);
    proc->setAdbPath(adbPathForScrcpy());
    const QString serial = s->serial;
    const quint64 token = s->token;
    const QColor color = s->color;
    connect(proc, &ExternalSession::log, this, [this, serial, color](const QString& line) { log(line, serial, color); });
    connect(proc, &ExternalSession::started, this, [this, serial, token] { onSessionStarted(serial, token); });
    connect(proc, &ExternalSession::exited, this,
            [this, serial, token](int code, bool failedToStart) { onSessionExited(serial, token, code, failedToStart); });
    s->proc = proc;
    proc->start();   // a failed start may report back (and end the session) before this returns
}

void AppController::onSessionStarted(const QString& serial, quint64 token)
{
    Session* s = liveSession(serial, token);
    if (!s)
        return;
    m_window->setStatus(QStringLiteral("connected → %1").arg(s->ip), QColor(theme::kAccent));
    if (s->attempt == 0) {
        rememberOnConnect(serial, s->color);
        if (!m_shuttingDown)
            Toast::show(QStringLiteral("Connected"), QStringLiteral("scrcpy connected to %1").arg(serial));
    } else {
        log(QStringLiteral("Reconnected."), serial, s->color);
    }
    updateTitle();
    rebuildRows();
}

// The reconnect policy: wireless only, at most kMaxReconnects tries kReconnectDelayMs apart, never
// after a user stop or a clean exit (code 0: the scrcpy window was closed).
void AppController::onSessionExited(const QString& serial, quint64 token, int code, bool failedToStart)
{
    Session* s = liveSession(serial, token);
    if (!s)
        return;
    if (s->proc) {
        s->proc->deleteLater();   // we are inside its signal
        s->proc.clear();
    }
    if (failedToStart) {
        log(QStringLiteral("ERROR: '%1' could not be started. Is scrcpy installed and on PATH, or is its path set in "
                           "Settings?").arg(scrcpyPath()), serial, s->color);
        endSession(serial);
        return;
    }
    log(QStringLiteral("scrcpy exited (code %1)").arg(code), serial, s->color);
    if (s->userStopped || code == 0 || !s->autoReconnect || m_shuttingDown) {
        endSession(serial);
        return;
    }
    if (s->attempt >= kMaxReconnects) {
        log(QStringLiteral("Auto-reconnect: gave up after %1 attempt(s).").arg(kMaxReconnects), serial, s->color);
        endSession(serial);
        return;
    }
    ++s->attempt;
    m_window->setStatus(QStringLiteral("reconnecting → %1").arg(s->ip), QColor(theme::kWarn));
    log(QStringLiteral("Connection dropped — reconnecting (attempt %1/%2)…").arg(s->attempt).arg(kMaxReconnects),
        serial, s->color);
    QTimer::singleShot(kReconnectDelayMs, this, [this, serial, token] { launch(serial, token); });
}

void AppController::disconnectSession(const QString& serial)
{
    const QString key = existingSessionKey(serial);
    if (key.isEmpty())
        return;
    if (m_native->has(key)) {
        m_native->stop(key);   // user stop: no reconnect; ended() follows once it has stopped
        return;
    }
    const auto it = m_sessions.find(key);
    if (it == m_sessions.end())
        return;
    Session* s = it->second.get();
    s->userStopped = true;
    if (s->proc && s->proc->isRunning())
        s->proc->stop();   // graceful; exited() then ends the session
    else if (!s->proc)
        endSession(key);   // between attempts: nothing to wait for
}

void AppController::endSession(const QString& serial)
{
    const auto it = m_sessions.find(serial);
    if (it == m_sessions.end())
        return;
    const QString ip = it->second->ip;
    if (ExternalSession* proc = it->second->proc) {
        disconnect(proc, nullptr, this, nullptr);
        proc->deleteLater();
    }
    m_sessions.erase(it);
    afterSessionEnded(ip);
}

void AppController::afterSessionEnded(const QString& ip)
{
    updateTitle();
    const int n = sessionCount();
    if (n == 0)
        m_window->setStatus(QStringLiteral("idle"), QColor(theme::kMuted));
    else
        m_window->setStatus(QStringLiteral("%1 device(s) connected").arg(n), QColor(theme::kAccent));
    if (n == 0 && !m_shuttingDown)
        Toast::show(QStringLiteral("Disconnected"), QStringLiteral("%1 disconnected").arg(ip));
    rebuildRows();
    if (m_shuttingDown && n == 0)
        finishShutdown();
}

void AppController::updateTitle()
{
    const int n = sessionCount();
    QString single;
    if (n == 1 && !m_sessions.empty()) {
        single = m_sessions.begin()->second->ip;
    } else if (n == 1) {
        const QString serial = m_native->serials().constFirst();
        single = SessionOptions::isWirelessSerial(serial) ? serial.section(QLatin1Char(':'), 0, 0) : serial;
    }
    m_window->setTitleForSessions(n, single);
}

// ── device actions ───────────────────────────────────────────────────────────

void AppController::takeAdbScreenshot(const QString& serial)
{
    const QString target = serialFor(serial);
    if (target.isEmpty()) {
        log(QStringLiteral("ERROR: select a device first to take a screenshot."));
        return;
    }
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd_HH-mm-ss"));
    const QString name = QStringLiteral("screenshot-%1-%2.png").arg(QString(target).replace(QLatin1Char(':'), QLatin1Char('-')), stamp);
    const QString dir = m_settings->screenshotDir.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::PicturesLocation)
        : m_settings->screenshotDir;
    const QString path = QFileDialog::getSaveFileName(m_window.get(), QStringLiteral("Save screenshot to…"),
                                                      QDir(dir).filePath(name), QStringLiteral("PNG image (*.png)"));
    if (!path.isEmpty())
        saveAdbScreenshot(target, path);
}

// AdbClient normalises line endings, so the PNG comes through a raw QProcess of the same adb.
void AppController::saveAdbScreenshot(const QString& serial, const QString& path)
{
    const QString target = serialFor(serial);
    log(QStringLiteral("Capturing screenshot from %1 …").arg(target));
    auto* proc = new QProcess(this);
    proc->setProgram(adb()->program());
    proc->setArguments(adb()->prefixArgs()
                       + QStringList{QStringLiteral("-s"), target, QStringLiteral("exec-out"), QStringLiteral("screencap"),
                                     QStringLiteral("-p")});
    hideConsoleWindow(proc);
    QTimer::singleShot(kScreencapTimeoutMs, proc, [proc] { proc->kill(); });

    connect(proc, &QProcess::finished, this, [this, proc, path](int code, QProcess::ExitStatus status) {
        const QByteArray png = proc->readAllStandardOutput();
        const QString err = QString::fromUtf8(proc->readAllStandardError()).trimmed();
        proc->deleteLater();
        if (status != QProcess::NormalExit || code != 0 || !png.startsWith("\x89PNG")) {
            log(QStringLiteral("ERROR: screencap failed: %1")
                    .arg(!err.isEmpty() ? err : status != QProcess::NormalExit ? QStringLiteral("timed out") : QStringLiteral("no image data")));
            return;
        }
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(png) != png.size() || !file.commit()) {
            log(QStringLiteral("ERROR saving screenshot: %1").arg(file.errorString()));
            return;
        }
        log(QStringLiteral("Screenshot saved → %1  (%2 KB)").arg(native(path)).arg(png.size() / 1024));
        Toast::show(QStringLiteral("Screenshot saved"), native(path));
    });
    connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;   // timeouts and crashes end in finished()
        log(QStringLiteral("ERROR: screencap failed: adb failed to start (%1)").arg(proc->errorString()));
        proc->deleteLater();
    });
    proc->start();
}

void AppController::forgetDevice(const QString& id)
{
    std::optional<DeviceRecord> r = m_store->byId(id);
    if (!r)
        r = m_store->byEndpoint(id);
    if (!r) {
        log(QStringLiteral("%1 is not a remembered device.").arg(id));
        return;
    }
    m_store->forget(r->id);
    m_store->save();
    log(QStringLiteral("Forgot %1 (removed from auto-connect list).").arg(r->displayName()));
    rebuildRows();
}

void AppController::renameDevice(const QString& id)
{
    std::optional<DeviceRecord> r = m_store->byId(id);
    if (!r)
        r = m_store->byEndpoint(id);
    if (!r) {
        log(QStringLiteral("Only remembered devices can be renamed; %1 is not one yet.").arg(id));
        return;
    }
    bool ok = false;
    const QString name = QInputDialog::getText(m_window.get(), QStringLiteral("Rename device"),
                                               QStringLiteral("Nickname (empty = model name):"), QLineEdit::Normal,
                                               r->nickname, &ok).trimmed();
    if (!ok)
        return;
    m_store->rename(r->id, name);
    m_store->save();
    log(name.isEmpty() ? QStringLiteral("Cleared the nickname of %1.").arg(r->id)
                       : QStringLiteral("Renamed %1 → %2").arg(r->displayName(), name));
    rebuildRows();
}

void AppController::disconnectAdb(const QString& serial)
{
    const QString target = serialFor(serial);
    if (target.isEmpty())
        return;
    log(QStringLiteral("Disconnecting ADB for %1 …").arg(target));
    // Stop a live session first so the drop it causes does not trigger auto-reconnect.
    disconnectSession(target);
    QPointer<AppController> self(this);
    adb()->run({QStringLiteral("disconnect"), target}, kAdbShortTimeoutMs, [self](const AdbResult& r) {
        if (!self)
            return;
        const QString out = resultText(r, kAdbShortTimeoutMs);
        self->log(QStringLiteral("  → %1").arg(out.isEmpty() ? QStringLiteral("disconnected") : out));
        self->detect();
    });
}

// USB -> Wi-Fi: read the device's Wi-Fi address, `adb tcpip 5555`, then `adb connect ip:5555`.
void AppController::switchToTcpip(const QString& serial)
{
    const QString target = serialFor(serial);
    if (target.isEmpty())
        return;
    if (SessionOptions::isWirelessSerial(target)) {
        log(QStringLiteral("%1 is already connected over Wi-Fi.").arg(target));
        return;
    }
    log(QStringLiteral("Switching %1 to TCP/IP (adb tcpip %2)…").arg(target).arg(kTcpipPort));
    QPointer<AppController> self(this);
    adb()->run({QStringLiteral("-s"), target, QStringLiteral("shell"), QStringLiteral("ip"), QStringLiteral("route")},
               kAdbShortTimeoutMs, [self, target](const AdbResult& route) {
        if (!self)
            return;
        static const QRegularExpression kSrc(QStringLiteral(R"(\bsrc\s+(\d+\.\d+\.\d+\.\d+))"));
        QString ip;
        for (const QString& line : route.stdOut.split(QLatin1Char('\n'))) {
            const QRegularExpressionMatch m = kSrc.match(line);
            if (m.hasMatch() && (ip.isEmpty() || line.contains(QLatin1String("wlan"))))
                ip = m.captured(1);
        }
        self->adb()->run({QStringLiteral("-s"), target, QStringLiteral("tcpip"), QString::number(kTcpipPort)},
                         kAdbShortTimeoutMs, [self, ip](const AdbResult& r) {
            if (!self)
                return;
            const QString out = resultText(r, kAdbShortTimeoutMs);
            self->log(QStringLiteral("  → %1").arg(out.isEmpty() ? QStringLiteral("(done)") : out));
            if (!r.ok())
                return;
            if (ip.isEmpty()) {
                self->log(QStringLiteral("Could not read the device's Wi-Fi address; enter it under MANUAL CONNECTION."));
                return;
            }
            const QString endpoint = QStringLiteral("%1:%2").arg(ip).arg(kTcpipPort);
            QTimer::singleShot(2000, self, [self, endpoint] {   // adbd restarts in TCP mode first
                self->adb()->run({QStringLiteral("connect"), endpoint}, kAdbShortTimeoutMs, [self, endpoint](const AdbResult& c) {
                    if (!self)
                        return;
                    self->log(QStringLiteral("adb connect %1 → %2").arg(endpoint, resultText(c, kAdbShortTimeoutMs)));
                    self->detect();
                });
            });
        });
    });
}

void AppController::copyConnectCommand(const QString& serial)
{
    QString target = serialFor(serial);
    if (const std::optional<DeviceRecord> r = m_store->byId(serial.trimmed()); r && !r->endpoints.isEmpty())
        target = r->endpoints.first();
    if (target.isEmpty())
        return;
    QGuiApplication::clipboard()->setText(QStringLiteral("adb connect %1").arg(target));
    log(QStringLiteral("Copied: adb connect %1").arg(target));
}

} // namespace sp::ui
