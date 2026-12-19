#include "sp/ui/AppController.h"

#include "sp/DeviceStore.h"
#include "sp/Settings.h"
#include "sp/adb/AdbClient.h"
#include "sp/adb/AdbParse.h"
#include "sp/session/ScrcpySession.h"
#include "sp/ui/AdbTasks.h"
#include "sp/ui/AppPaths.h"
#include "sp/ui/ConsoleWidget.h"
#include "sp/ui/DeviceDirectory.h"
#include "sp/ui/DeviceOptionsDialog.h"
#include "sp/ui/DualSessionPage.h"
#include "sp/ui/ExternalSessionManager.h"
#include "sp/ui/Fonts.h"
#include "sp/ui/LayoutDialog.h"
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
#include <QStandardPaths>
#include <QTabWidget>
#include <QTimer>

#include <algorithm>
#include <utility>

namespace sp::ui {

using paths::native;

namespace {

constexpr int kShutdownGraceMs = 4000;   // ExternalSession::stop() kills after 3 s

// An adb serial that is a Wi-Fi transport: ip:port, or the mDNS serial adb gives a paired phone it
// connected by itself ("adb-<serial>-<id>._adb-tls-connect._tcp"). `adb tcpip` on one of those
// would restart adbd in plain TCP mode and drop the connection it runs over.
bool onWifi(const QString& serial)
{
    adbparse::DeviceEntry entry;
    entry.serial = serial;
    return SessionOptions::isWirelessSerial(serial) || entry.isWireless();
}

} // namespace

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
        const QString backup = paths::moveAside(path);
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

    m_devices = std::make_unique<DeviceDirectory>(m_store.get());
    m_adbTasks = std::make_unique<AdbTasks>([this] { return adb(); }, this);   // a child too: findChildren reaches its processes
    connect(m_adbTasks.get(), &AdbTasks::log, this, [this](const QString& line) { log(line); });
    connect(m_adbTasks.get(), &AdbTasks::detectRequested, this, &AppController::requestDetect);
    m_external = std::make_unique<ExternalSessionManager>([this] {
        return ExternalSessionManager::Environment{adb(), scrcpyPath(), paths::absoluteProgram(adb()->program()),
                                                   m_settings->forceWirelessAdb};
    });
    connect(m_external.get(), &ExternalSessionManager::log, this,
            [this](const QString& line, const QString& prefix, const QColor& color) { log(line, prefix, color); });
    connect(m_external.get(), &ExternalSessionManager::started, this, &AppController::onExternalStarted);
    connect(m_external.get(), &ExternalSessionManager::reconnecting, this, [this](const QString& serial) {
        m_window->setStatus(QStringLiteral("reconnecting → %1").arg(m_external->ip(serial)), QColor(theme::kWarn));
    });
    connect(m_external.get(), &ExternalSessionManager::ended, this, &AppController::afterSessionEnded);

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
        syncPair();
        updateTitle();
        rebuildRows();
    });
    connect(m_native.get(), &NativeSessionManager::ended, this, [this](const QString& serial) {
        afterSessionEnded(SessionOptions::isWirelessSerial(serial) ? serial.section(QLatin1Char(':'), 0, 0) : serial);
    });

    Sidebar* sidebar = m_window->sidebar();
    sidebar->setOptions(m_settings->defaultOptions);
    sidebar->setForceWireless(m_settings->forceWirelessAdb);
    sidebar->setDualPane(m_settings->dualPane);
    m_window->console()->applyLogStyle(*m_settings);
    m_tray->setAutoMinimize(m_settings->minimizeToTray);

    connect(sidebar, &Sidebar::detectRequested, this, &AppController::detect);
    connect(sidebar, &Sidebar::connectRequested, this, &AppController::connectTo);
    connect(sidebar, &Sidebar::deviceAction, this, &AppController::onDeviceAction);
    connect(sidebar, &Sidebar::screenshotRequested, this, &AppController::takeAdbScreenshot);
    connect(sidebar, &Sidebar::pairRequested, this, &AppController::openPairDialog);
    connect(sidebar, &Sidebar::settingsRequested, this, &AppController::openSettings);
    connect(sidebar, &Sidebar::layoutRequested, this, &AppController::openLayoutDialog);
    connect(sidebar, &Sidebar::optionsChanged, this, [this](const SessionOptions& options) {
        m_settings->defaultOptions = options;
        m_settings->save();
    });
    connect(sidebar, &Sidebar::forceWirelessChanged, this, [this](bool on) {
        m_settings->forceWirelessAdb = on;
        m_settings->save();
    });

    connect(m_window.get(), &MainWindow::quitRequested, this, &AppController::shutdown);
    connect(m_window.get(), &MainWindow::tabCloseRequested, this, [this](int index) {
        // The tab's close button and Ctrl+W: a user stop; the tab goes once the session has stopped.
        // A dual pane tab closes both phones.
        const QStringList serials = m_native->serialsOfPage(m_window->tabs()->widget(index));
        for (const QString& serial : serials)
            disconnectSession(serial);
    });
    connect(m_tray, &TrayController::quitRequested, m_window.get(), &QWidget::close);
    connect(m_settings.get(), &Settings::changed, this, &AppController::applySettings);
}

AppController::~AppController()
{
    m_shuttingDown = m_shutdownDone = true;
    m_adbTasks.reset();   // reaps the screencaps still running
    disconnect(m_native.get(), nullptr, this, nullptr);
    m_native.reset();     // deletes the tabs, then stops their sessions (bounded)
    disconnect(m_external.get(), nullptr, this, nullptr);
    m_external.reset();   // kills every scrcpy that still runs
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
    m_external->setPrefixArgs(prefixArgs);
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
    if (m_autoMirroring) {   // nobody asked for this connect: no dialog at startup, the suggested name
        QDir().mkpath(recordDir());
        log(QStringLiteral("Auto-mirror: recording %1 to %2").arg(serial, QDir::toNativeSeparators(suggested)));
        return suggested;
    }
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
    return m_external->has(serial) || m_native->has(serial);
}

int AppController::sessionCount() const
{
    return m_external->count() + m_native->count();
}

AdbClient* AppController::adb()
{
    if (!m_adb) {
        m_ownedAdb = std::make_unique<AdbClient>(paths::adbProgram(m_settings->adbPathOverride, scrcpyPath()));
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
    return paths::scrcpyProgram(m_settings->scrcpyPathOverride);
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
    log(QStringLiteral("Using adb: %1").arg(paths::describeProgram(adb()->program())));
    log(QStringLiteral("Using scrcpy: %1").arg(paths::describeProgram(scrcpyPath())));
    const QString server = paths::bundledServerPath();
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

// A fresh adb server (wireless devices are reachable right after a reboot), then Detect.
void AppController::restartAdbServer()
{
    m_window->sidebar()->setScanning(true);   // Detect follows; Discovery's finish clears it
    m_adbTasks->restartServer([this] { enableTcpipForLastDevice(); });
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
    m_adbTasks->enableTcpip(port);   // Detect follows 1 s later
}

void AppController::shutdown()
{
    if (m_shuttingDown)
        return;
    m_shuttingDown = true;
    m_tray->hide();
    delete m_pairDialog.data();   // it refuses to close while adb runs, which would veto the quit

    Sidebar* sidebar = m_window->sidebar();
    m_settings->defaultOptions = sidebar->options();
    m_settings->forceWirelessAdb = sidebar->forceWireless();
    m_settings->save();
    m_store->save();

    m_external->stopAll();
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
    requestDetect();   // a running pass took its endpoint list before this one was remembered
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

void AppController::requestDetect()
{
    if (discovery()->isRunning())
        m_detectAgain = true;   // that pass listed the devices before whatever asked for this one
    else
        detect();
}

void AppController::onDiscoveryFinished(const QList<DiscoveredDevice>& online, const QStringList& unreachable)
{
    m_devices->setOnline(online, unreachable);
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

void AppController::rebuildRows()
{
    m_window->sidebar()->setDevices(deviceRows());
}

QList<SidebarDevice> AppController::deviceRows() const
{
    return m_devices->rows([this](const QString& serial, bool* connected, QColor* color) {
        if (m_native->has(serial)) {
            // A tab that ended in an error stays open for Retry, but the device is not connected.
            *connected = m_native->session(serial)->state() != ScrcpySession::State::Stopped;
            *color = m_native->color(serial);
            return true;
        }
        if (m_external->has(serial)) {
            *connected = true;
            *color = m_external->color(serial);
            return true;
        }
        return false;
    });
}

QString AppController::existingSessionKey(const QString& idOrSerial) const
{
    const QStringList keys = m_devices->sessionKeys(idOrSerial);
    for (const QString& k : keys)
        if (!k.isEmpty() && (m_external->has(k) || m_native->has(k)))
            return k;
    return {};
}

// The sidebar's options with the remembered device's sparse override on top.
SessionOptions AppController::optionsFor(const QString& idOrSerial, const QString& serial) const
{
    const std::optional<DeviceRecord> r = m_devices->recordFor(idOrSerial, serial);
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
        if (!m_devices->isOnline(r) || !existingSessionKey(r.id).isEmpty())
            continue;
        log(QStringLiteral("Auto-mirroring %1").arg(r.displayName()));
        m_autoMirroring = true;
        connectTo(r.id, false);
        m_autoMirroring = false;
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
    const std::optional<DeviceRecord> r = m_devices->remembered(id);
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
std::optional<DeviceRecord> AppController::currentRecord(const QString& id, const QStringList& endpoints) const
{
    std::optional<DeviceRecord> current = m_store->byId(id);
    for (qsizetype i = 0; !current && i < endpoints.size(); ++i)
        current = m_store->byEndpoint(endpoints.at(i));
    return current;
}

void AppController::applyDeviceOptions(const QString& id, const DeviceRecord& edited)
{
    std::optional<DeviceRecord> current = currentRecord(id, edited.endpoints);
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

// ── layout (single / dual pane) ──────────────────────────────────────────────

void AppController::openLayoutDialog()
{
    if (m_shuttingDown)
        return;
    if (m_layoutDialog) {
        m_layoutDialog->raise();
        m_layoutDialog->activateWindow();
        return;
    }
    QList<LayoutDialog::Device> devices;
    const QList<SidebarDevice> rows = deviceRows();
    for (const SidebarDevice& d : rows) {
        if (d.online || d.connected)
            devices << LayoutDialog::Device{d.id, d.title, d.serialOrEndpoint, d.connected,
                                            m_external->has(existingSessionKey(d.id))};
    }
    // The rows' ids: a phone's changes when it is remembered or its record merged.
    const auto rowId = [this](const QString& id) {
        const std::optional<DeviceRecord> r = m_devices->remembered(id);
        return r ? r->id : id;
    };
    auto* dialog = new LayoutDialog(devices, m_settings->dualPane, rowId(m_settings->dualLeftId),
                                    rowId(m_settings->dualRightId), m_fonts.get(), m_window.get());
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &QDialog::accepted, this, [this, dialog] {
        applyLayout(dialog->dualPane(), dialog->leftId(), dialog->rightId());
    });
    m_layoutDialog = dialog;
    dialog->show();
}

void AppController::applyLayout(bool dual, const QString& leftId, const QString& rightId)
{
    if (m_shuttingDown)
        return;
    const QStringList ids{leftId, rightId};   // copies: syncPair() may rewrite the saved ones
    m_settings->dualPane = dual;
    if (dual) {
        m_settings->dualLeftId = ids.at(0);
        m_settings->dualRightId = ids.at(1);
        for (int i = 0; i < 2; ++i)
            m_pairSerials[i] = m_devices->serialFor(ids.at(i));
    }
    m_settings->save();
    m_window->sidebar()->setDualPane(dual);
    syncPair();
    if (!dual)
        return;
    for (const QString& id : ids) {
        if (m_shuttingDown)
            return;   // the app was closed while connectTo() asked for a recording file
        const QString key = existingSessionKey(id);
        if (key.isEmpty() || (m_native->has(key) && m_native->session(key)->state() == ScrcpySession::State::Stopped))
            connectTo(id, false);
        if (m_native->has(key))
            m_native->dock(key);   // picked for the shared tab: out of its own window, if it has one
    }
    if (DualSessionPage* page = m_native->dualPage())
        m_window->tabs()->setCurrentWidget(page);
}

void AppController::syncPair()
{
    if (!m_settings->dualPane) {
        m_native->setPair({}, {});
        return;
    }
    QString* const ids[] = {&m_settings->dualLeftId, &m_settings->dualRightId};
    QString keys[2];
    bool renamed = false;
    for (int i = 0; i < 2; ++i) {
        QString key = existingSessionKey(*ids[i]);
        if (key.isEmpty() && !m_pairSerials[i].isEmpty())
            key = existingSessionKey(m_pairSerials[i]);
        if (key.isEmpty())
            continue;
        m_pairSerials[i] = key;
        if (const std::optional<DeviceRecord> r = m_devices->recordFor(key, key); r && r->id != *ids[i]) {
            *ids[i] = r->id;
            renamed = true;
        }
        if (m_native->has(key))
            keys[i] = key;
    }
    if (renamed)
        m_settings->save();
    m_native->setPair(keys[0], keys[1]);
}

// ── sessions (external window) ───────────────────────────────────────────────

void AppController::connectTo(const QString& idOrEndpoint, bool external)
{
    if (m_shuttingDown)
        return;
    const QString serial = m_devices->serialFor(idOrEndpoint);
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
    if (external && m_native->has(existing) && m_native->session(existing)->state() == ScrcpySession::State::Stopped) {
        log(QStringLiteral("%1 still has an ended in-app tab; close that tab first to open an external window.")
                .arg(existing));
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
    if (m_adbTasks->isSwitching(serial)) {   // the device menu's "Switch USB → Wi-Fi" is running
        log(QStringLiteral("%1 is switching to Wi-Fi (adb tcpip); connect once it is done.").arg(serial));
        return;
    }
    if (!external) {
        connectNative(idOrEndpoint, serial);
        return;
    }

    const SessionOptions options = optionsFor(idOrEndpoint, serial);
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
        // Detect goes on behind the dialog and may have mirrored this very device meanwhile.
        if (const QString key = existingSessionKey(idOrEndpoint); !key.isEmpty()) {
            log(QStringLiteral("Already connected to %1.").arg(key));
            return;
        }
    }

    const QStringList colors = theme::sessionColors();
    const QColor color(colors.at(m_colorIndex++ % colors.size()));
    m_external->add(serial, options, recordBase, color);
    logDeviceInfo(serial, color);
    if (!recordBase.isEmpty())
        log(QStringLiteral("Recording → %1  (close the scrcpy window to finalise)").arg(native(recordBase)), serial, color);
    m_window->setStatus(QStringLiteral("connecting → %1").arg(m_external->ip(serial)), QColor(theme::kAccent));
    updateTitle();
    rebuildRows();
    m_external->launch(serial);   // a start that fails at once ends the session in here
}

void AppController::onExternalStarted(const QString& serial, bool reconnected)
{
    m_window->setStatus(QStringLiteral("connected → %1").arg(m_external->ip(serial)), QColor(theme::kAccent));
    if (!reconnected) {
        rememberOnConnect(serial, m_external->color(serial));
        if (!m_shuttingDown)
            Toast::show(QStringLiteral("Connected"), QStringLiteral("scrcpy connected to %1").arg(serial));
    }
    updateTitle();
    rebuildRows();
}

void AppController::logDeviceInfo(const QString& serial, const QColor& color)
{
    const QString line = m_devices->infoLine(serial);
    if (!line.isEmpty())
        log(QStringLiteral("  ") + line, serial, color);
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
        // Detect goes on behind the dialog and may have mirrored this very device meanwhile.
        if (const QString key = existingSessionKey(idOrEndpoint); !key.isEmpty()) {
            log(QStringLiteral("Already connected to %1.").arg(key));
            return;
        }
    }
    const QStringList colors = theme::sessionColors();
    const QColor color(colors.at(m_colorIndex % colors.size()));

    // Force Wireless: a USB serial goes over Wi-Fi (the device's own Wi-Fi transport if it is online,
    // else adb tcpip + connect first), so the cable is free; any failure mirrors over USB.
    if (m_settings->forceWirelessAdb && !onWifi(serial)) {
        if (const QString wireless = m_devices->onlineWirelessSerial(serial); !wireless.isEmpty()) {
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
            if (!endpoint.isEmpty()) {
                self->m_devices->rememberSwitchedEndpoint(serial, endpoint);
                self->log(QStringLiteral("Saved %1 for auto-connect on next startup.").arg(endpoint), serial, color);
            }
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
    const QString jar = m_serverJarForTests.isEmpty() ? paths::bundledServerPath() : m_serverJarForTests;
    QString title = m_devices->title(idOrEndpoint, serial);
    if (title == serial && serial != infoSerial)
        title = m_devices->title(idOrEndpoint, infoSerial);
    if (!m_native->open(adb(), serial, options, jar, title, color, recordPath))
        return false;   // logged
    logDeviceInfo(m_devices->onlineDevice(serial) ? serial : infoSerial, color);
    if (!recordPath.isEmpty())
        log(QStringLiteral("Recording → %1  (a new file after each reconnect)").arg(native(recordPath)),
            serial, color);
    updateTitle();
    rebuildRows();
    return true;
}

void AppController::onNativeStreaming(const QString& serial)
{
    rememberOnConnect(serial, m_native->color(serial));
    if (!m_shuttingDown)
        Toast::show(QStringLiteral("Connected"), QStringLiteral("mirroring %1").arg(serial));
    updateTitle();
    rebuildRows();
}

void AppController::rememberOnConnect(const QString& serial, const QColor& color)
{
    const QString line = m_devices->rememberOnConnect(serial);
    if (!line.isEmpty())
        log(line, serial, color);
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
    m_external->stop(key);       // graceful; ended() follows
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
    if (n == 1 && m_external->count() > 0) {
        single = m_external->firstIp();
    } else if (n == 1) {
        const QString serial = m_native->serials().constFirst();
        single = SessionOptions::isWirelessSerial(serial) ? serial.section(QLatin1Char(':'), 0, 0) : serial;
    }
    m_window->setTitleForSessions(n, single);
}

// ── device actions ───────────────────────────────────────────────────────────

void AppController::takeAdbScreenshot(const QString& serial)
{
    const QString target = m_devices->serialFor(serial);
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

void AppController::saveAdbScreenshot(const QString& serial, const QString& path)
{
    m_adbTasks->saveScreenshot(m_devices->serialFor(serial), path);
}

void AppController::forgetDevice(const QString& id)
{
    const std::optional<DeviceRecord> r = m_devices->remembered(id);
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
    const std::optional<DeviceRecord> r = m_devices->remembered(id);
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
    // The record as it is now: a Detect pass may have merged it while the dialog was open.
    const std::optional<DeviceRecord> current = currentRecord(r->id, r->endpoints);
    if (!current) {
        log(QStringLiteral("%1 was forgotten while the Rename dialog was open; nothing saved.").arg(r->displayName()));
        return;
    }
    m_store->rename(current->id, name);
    m_store->save();
    log(name.isEmpty() ? QStringLiteral("Cleared the nickname of %1.").arg(current->id)
                       : QStringLiteral("Renamed %1 → %2").arg(current->displayName(), name));
    rebuildRows();
}

void AppController::disconnectAdb(const QString& serial)
{
    const QString target = m_devices->serialFor(serial);
    if (target.isEmpty())
        return;
    log(QStringLiteral("Disconnecting ADB for %1 …").arg(target));
    // Stop a live session first so the drop it causes does not trigger auto-reconnect.
    disconnectSession(target);
    m_adbTasks->disconnectDevice(target);   // Detect follows
}

// USB -> Wi-Fi: read the device's Wi-Fi address, `adb tcpip 5555`, then `adb connect ip:5555`.
void AppController::switchToTcpip(const QString& serial)
{
    const QString target = m_devices->serialFor(serial);
    if (target.isEmpty())
        return;
    if (onWifi(target)) {
        log(QStringLiteral("%1 is already connected over Wi-Fi.").arg(target));
        return;
    }
    if (m_native->isSwitching(target)) {   // a Force Wireless connect runs the same steps
        log(QStringLiteral("Force Wireless: %1 is already switching to Wi-Fi.").arg(target));
        return;
    }
    m_adbTasks->switchToTcpip(target);
}

void AppController::copyConnectCommand(const QString& serial)
{
    QString target = m_devices->serialFor(serial);
    if (const std::optional<DeviceRecord> r = m_store->byId(serial.trimmed()); r && !r->endpoints.isEmpty())
        target = r->endpoints.first();
    if (target.isEmpty())
        return;
    QGuiApplication::clipboard()->setText(QStringLiteral("adb connect %1").arg(target));
    log(QStringLiteral("Copied: adb connect %1").arg(target));
}

} // namespace sp::ui
