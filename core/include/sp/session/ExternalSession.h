#pragma once

#include "sp/SessionOptions.h"

#include <QObject>
#include <QString>
#include <QStringList>

class QProcess;

namespace sp {

// Fallback "external window" mode: runs a stock scrcpy binary with the CLI form of the options and
// pipes its output to `log`. No reconnect here (the AppController owns that policy).
class ExternalSession : public QObject
{
    Q_OBJECT

public:
    ExternalSession(QString scrcpyPath, QString serial, SessionOptions options, bool forceWireless,
                    QObject* parent = nullptr);
    ~ExternalSession() override; // a still-running child is killed and reaped

    // Arguments placed before the scrcpy CLI args, e.g. {"fake_scrcpy_bin.py"} with scrcpyPath "python"
    // in tests. They are not shown in the logged command line.
    void setPrefixArgs(const QStringList& prefixArgs);
    // The adb the scrcpy child should use (env ADB=<path>, read by scrcpy); "" = scrcpy's own lookup (PATH).
    void setAdbPath(const QString& adbPath);

    void start(); // QProcess, merged channels, no console window; log("$ scrcpy …") then each output line
    void stop();  // graceful: Windows -> WM_CLOSE to the process' visible top-level windows (EnumWindows),
                  // else terminate(); still running after 3 s -> kill()
    bool isRunning() const;

signals:
    void log(const QString& line);
    void started();
    void exited(int code, bool failedToStart); // code is -1 after a crash or kill

private:
    void readOutput();
    void flushPartialLine();
    QString displayCommand(const QStringList& args) const;

    QString m_scrcpyPath, m_serial;
    SessionOptions m_options;
    bool m_forceWireless;
    QStringList m_prefixArgs;
    QString m_adbPath;
    QProcess* m_proc = nullptr;
    QByteArray m_partial;
};

} // namespace sp
