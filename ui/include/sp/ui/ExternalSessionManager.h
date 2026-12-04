#pragma once

#include "sp/SessionOptions.h"

#include <QColor>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>
#include <map>
#include <memory>

namespace sp {
class AdbClient;
} // namespace sp

namespace sp::ui {

// The external-window sessions of AppController (the Python launcher's Session + its _run loop):
// one stock scrcpy process per adb serial, its output in the console under the session colour.
// Resolving the device and its options, the "Already connected" check and the colour stay with
// the controller; this class runs the sessions:
//
//   add() + launch() -> (wireless: `adb connect`) -> scrcpy starts -> started()
//   stop()           -> user stop (graceful, so a recording is finalised); ended() follows
//   scrcpy exits     -> the reconnect policy: wireless devices with autoReconnect only, at most 3
//                       tries 2 s apart, never after a user stop or a clean exit (code 0: the scrcpy
//                       window was closed); each try records to its own -reconnectN file.
class ExternalSessionManager : public QObject {
    Q_OBJECT
public:
    // What a launch needs from the application, asked for at each use (settings may change).
    struct Environment {
        AdbClient* adb = nullptr;
        QString scrcpyPath;
        QString adbPath;            // env ADB of the scrcpy child, "" = scrcpy's own lookup
        bool forceWireless = false;
    };

    explicit ExternalSessionManager(std::function<Environment()> environment, QObject* parent = nullptr);
    ~ExternalSessionManager() override;   // kills every scrcpy that still runs

    // Arguments put before the scrcpy CLI args, e.g. {"fake_scrcpy_bin.py"} with scrcpy path "python".
    void setPrefixArgs(const QStringList& prefixArgs);

    bool has(const QString& serial) const;
    int count() const;
    QColor color(const QString& serial) const;
    QString ip(const QString& serial) const;   // the address part of a wireless serial, else the serial
    QString firstIp() const;                   // ip() of the first session, "" when there is none

    // Registers the session (`recordBase`: the chosen recording file, "" = not recording); launch()
    // then runs its first attempt. Two steps so the controller can log and refresh in between: a
    // start that fails at once ends the session inside launch().
    void add(const QString& serial, const SessionOptions& options, const QString& recordBase, const QColor& color);
    void launch(const QString& serial);

    void stop(const QString& serial);   // user stop: no reconnect
    void stopAll();                     // shutdown: stop() every session

signals:
    void log(const QString& line, const QString& prefix, const QColor& color);
    void started(const QString& serial, bool reconnected);   // scrcpy runs (first attempt or a reconnect)
    void reconnecting(const QString& serial);                // the connection dropped; another attempt follows
    void ended(const QString& ip);                           // the session is gone

private:
    struct Session;

    Session* liveSession(const QString& serial, quint64 token);
    void launch(const QString& serial, quint64 token);
    void startProcess(Session* s);
    void onStarted(const QString& serial, quint64 token);
    void onExited(const QString& serial, quint64 token, int code, bool failedToStart);
    void endSession(const QString& serial);

    std::function<Environment()> m_environment;
    QStringList m_prefixArgs;
    std::map<QString, std::unique_ptr<Session>> m_sessions;   // by adb serial
    quint64 m_nextToken = 1;
};

} // namespace sp::ui
