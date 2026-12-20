#pragma once

#include "sp/SessionOptions.h"

#include <QColor>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>

#include <functional>
#include <map>
#include <memory>

namespace sp {
class AdbClient;
struct AdbResult;
class ScrcpySession;
} // namespace sp

namespace sp::ui {

class DualSessionPage;
class Fonts;
class MainWindow;
class SessionTab;
class WirelessSwitcher;

// The native (in-app tab) sessions of AppController: one ScrcpySession + SessionTab per adb serial.
// Resolving the device, the options and the title, and the "Already connected" check stay with
// the controller; this class runs the sessions:
//
//   open()  -> (wireless: `adb connect`) -> session start -> tab in the main window
//   stop()  -> user stop (no reconnect); the tab and the session go once the session is Stopped
//   a terminal error keeps the tab, showing "Error: …" with Retry (start again) and Close (stop()).
//   Wireless devices get `adb connect` again on every Reconnecting and before a Retry, like the
//   external path's every attempt.
//
// Force Wireless (the controller calls it for a USB serial before open()):
//
//   switchToWireless() runs a WirelessSwitcher (see there) -> done("<ip>:5555"); any failed step:
//     a WARNING "Force Wireless: <step> failed — mirroring over USB" and done("").
//
// Recording: open() with a recordPath calls ScrcpySession::startRecording() before the session
// starts, so the file begins at the first packet (the session rolls over to -reconnectN files
// itself; a Retry before the first stream starts it again); the tab's Record button
// uses the record folder and picker set here.
//
// Tab state (dot colour, header status) follows the session; full screen is shared with the main
// window (F11, the tab's Fullscreen button, Escape). Session output goes to the console under the
// session colour through log().
//
// Detach (a double-click on the tab, the tab's Detach button) moves the SessionTab widget out of
// the tab area into a FloatingSessionWindow owned here; the session and its view carry on (the
// view's GL context is recreated). That window's close button and the tab's Dock button re-dock:
// the tab goes back right after the Console, made current. A floating tab's full screen is its
// window's own. Shutdown (stopAll) closes the floating windows after stopping the sessions; a
// removed session takes its floating window with it.
//
// Dual pane (setPair): while both sessions of the pair have a docked tab, the two SessionTabs share
// one DualSessionPage, titled "<left> / <right>". It splits back into single tabs when one of them
// ends or is detached, and forms again when it docks or is opened again (the controller calls
// setPair() on changed()).
class NativeSessionManager : public QObject {
    Q_OBJECT
public:
    NativeSessionManager(MainWindow* window, Fonts* fonts, QObject* parent = nullptr);
    ~NativeSessionManager() override;   // deletes every tab, then its session (joins its threads)

    void setPortRange(int first, int last);   // every later session (tests: the fake server's port)
    void setScreenshotDir(const QString& dir);   // for every tab, now and later
    void setRecordDir(const QString& dir);       // for every tab, now and later
    void setRecordPathPicker(std::function<QString(const QString& suggested)> picker);   // ditto; {} = dialog
    // Whether later tabs open with the stats overlay; a tab's Stats toggle updates it and emits
    // showStatsChanged() (the controller saves it as Settings::showStats).
    void setShowStats(bool on);
    bool showStats() const { return m_showStats; }

    // Starts a session for `serial` and adds its tab (made current). Returns false (and logs) when
    // `serverJarPath` is empty or the serial already has a native session. A non-empty
    // `recordPath` is recorded from the session's first packet.
    bool open(AdbClient* adb, const QString& serial, const SessionOptions& options, const QString& serverJarPath,
              const QString& title, const QColor& color, const QString& recordPath = {});

    bool has(const QString& serial) const;
    int count() const;
    QStringList serials() const;
    QColor color(const QString& serial) const;
    bool isStreaming(const QString& serial) const;
    ScrcpySession* session(const QString& serial) const;
    SessionTab* tab(const QString& serial) const;
    // The serial behind a tab page ("" if it is not one of ours); of a dual pane page the active phone's.
    QString serialOfTab(const QWidget* page) const;
    QStringList serialsOfPage(const QWidget* page) const;   // one, a dual pane page's two, or none

    // The two sessions that share one tab; "" for either = single pane.
    void setPair(const QString& leftSerial, const QString& rightSerial);
    DualSessionPage* dualPage() const { return m_dual; }   // null while nothing is paired up

    // Force Wireless for a USB serial (see above). One switch per serial at a time: the caller checks
    // isSwitching() first (a second call while one runs is ignored). `done` runs on this thread,
    // never after stopAll() or the manager's destruction. A serial that is wireless already
    // (ip:port, an mDNS adb-…._adb-tls-connect._tcp) is not switched: done("") at once.
    void switchToWireless(AdbClient* adb, const QString& usbSerial, const QColor& color,
                          std::function<void(const QString& endpoint)> done);
    bool isSwitching(const QString& usbSerial) const;

    void stop(const QString& serial);   // user stop: no reconnect; tab + session removed when Stopped
    void stopAll();                     // shutdown: stop() every session, drop every pending switch
    // Start a Stopped (errored) session again (wireless: after `adb connect`) and show its tab.
    void retry(const QString& serial);

    void detach(const QString& serial);   // tab -> its own window (no-op when floating or unknown)
    void dock(const QString& serial);     // floating window -> tab 1, made current

signals:
    void log(const QString& line, const QString& prefix, const QColor& color);
    void firstStreaming(const QString& serial);   // once per session, the first time it streams
    void ended(const QString& serial);            // tab and session removed
    void changed();   // a session was added, removed, streams again or ended in an error (rows, title)
    void showStatsChanged(bool on);   // the user toggled a tab's stats overlay

private:
    struct Entry;

    Entry* entry(const QString& serial) const;
    void startSession(const QString& serial);
    void startPendingRecording(Entry* e);
    bool adbConnect(const QString& serial, int timeoutMs, std::function<void()> then);
    void onStateChanged(const QString& serial);
    void remove(const QString& serial);
    void syncFullscreen();
    void updatePair();   // form or split the dual page as m_pairLeft / m_pairRight and their tabs allow
    void splitPair();
    QWidget* pageOf(SessionTab* tab) const;            // the dual page if it holds `tab`, else `tab`
    SessionTab* activeTabOf(QWidget* page) const;      // null for the Console
    SessionTab* currentPartner(const SessionTab* tab) const;   // the other phone if the dual page is current
    void updateDots(SessionTab* tab);
    void showStatusOf(QWidget* page);

    MainWindow* m_window;
    Fonts* m_fonts;
    int m_portFirst = 0, m_portLast = 0;
    QString m_screenshotDir;
    QString m_recordDir;
    std::function<QString(const QString&)> m_recordPicker;
    bool m_showStats = false;
    quint64 m_nextToken = 1;
    std::map<QString, std::unique_ptr<Entry>> m_entries;   // by adb serial
    QString m_pairLeft, m_pairRight;
    QPointer<DualSessionPage> m_dual;
    WirelessSwitcher* m_switcher;   // Force Wireless; owned (child)
};

} // namespace sp::ui
