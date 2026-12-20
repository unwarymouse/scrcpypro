#pragma once

#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>

class QProcess;

namespace sp {

// Outcome of one finished (or abandoned) adb invocation. Line endings are normalised to "\n".
struct AdbResult
{
    int exitCode = -1;
    QString stdOut, stdErr;
    bool timedOut = false, failedToStart = false;

    bool ok() const { return exitCode == 0 && !timedOut && !failedToStart; }
    QString combined() const; // stdout + stderr, trimmed
};

// Drives an adb binary (the bundled one in the app, `python fake_adb.py` in tests). Every child
// process is created without a console window, and every call carries a timeout.
class AdbClient : public QObject
{
    Q_OBJECT

public:
    explicit AdbClient(QString program, QStringList prefixArgs = {}, QObject* parent = nullptr);
    // Kills and reaps every run() still in flight (a tunnel "--remove" first gets 2 s to finish);
    // their `done` callbacks are never called.
    ~AdbClient() override;

    // <exe dir>/adb/adb(.exe) -> <exe dir>/adb(.exe) -> "adb" (resolved through PATH).
    static QString locateBundledAdb();

    QString program() const;
    QStringList prefixArgs() const;

    // Asynchronous; `done` runs exactly once on this object's thread. On timeout the process is
    // killed and the result has timedOut set. timeoutMs <= 0 means no timeout.
    void run(const QStringList& args, int timeoutMs, std::function<void(AdbResult)> done);

    // Blocking; safe from worker threads (the QProcess lives in the calling thread).
    AdbResult runSync(const QStringList& args, int timeoutMs);

    // Started process with merged stdout/stderr; the caller owns its lifetime.
    QProcess* startLongRunning(const QStringList& args, QObject* parent);

    // "adb -s X push ..." as shown in the console, whatever the real program is.
    QString displayCommand(const QStringList& args) const;

signals:
    void commandStarted(const QString& display);

private:
    QString m_program;
    QStringList m_prefixArgs;
};

} // namespace sp
