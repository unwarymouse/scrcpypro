#pragma once

#include <QDialog>
#include <QString>

class QCloseEvent;
class QLabel;
class QLineEdit;
class QPushButton;

namespace sp {
class AdbClient;
struct AdbResult;
} // namespace sp

namespace sp::ui {

// Wireless-debugging pairing wizard (Android 11+: Settings → Developer options → Wireless debugging
// → "Pair device with pairing code", which shows an ip:port and a 6-digit code).
//
// Fields: the pairing "ip:port" (pairAddressEdit), the 6-digit code (pairCodeEdit) and the connect
// port (connectPortEdit, default 5555; the connect IP is the pairing IP). Pair (objectName
// "primary") is enabled only while all three are valid; it runs `adb pair ip:port code` (30 s),
// then `adb connect ip:port` (10 s). The status line (statusLabel) reads "Pairing…", "Paired ·
// connecting…", then "Connected"; a failure shows adb's output in red and re-enables the button.
// After a successful pair whose connect failed, the button reads "Connect" and only retries the
// connect (a pairing code works once); the pairing fields are then locked.
//
// While a command runs the dialog ignores Esc, Cancel and close requests. On success it emits
// paired("ip:port") and the Cancel button (objectName "ghost") turns into Close. Every adb command
// line is emitted through log() as "$ adb …", the pairing code masked as "******". `adb` is not owned and must outlive the dialog.
class PairDialog : public QDialog {
    Q_OBJECT
public:
    explicit PairDialog(AdbClient* adb, QWidget* parent = nullptr);

    QString pairedEndpoint() const;   // "ip:port" after a successful connect, else empty
    bool isBusy() const;              // a pair or connect command is running

public slots:
    void reject() override;           // ignored while busy

signals:
    void log(const QString& line);
    void paired(const QString& connectEndpoint);

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    enum class Stage { Idle, Pairing, PairedIdle, Connecting, Done };

    void build();
    void updateButtons();
    void onPrimaryClicked();
    void startPair();
    void startConnect();
    void onPairDone(const AdbResult& result);
    void onConnectDone(const QString& endpoint, const AdbResult& result);
    void setStage(Stage stage);
    void setStatus(const QString& text, const char* color);
    QString pairingHost() const;
    bool inputsValid() const;

    AdbClient* m_adb = nullptr;
    Stage m_stage = Stage::Idle;
    QString m_endpoint;

    QLineEdit* m_address = nullptr;
    QLineEdit* m_code = nullptr;
    QLineEdit* m_port = nullptr;
    QLabel* m_status = nullptr;
    QPushButton* m_primary = nullptr;
    QPushButton* m_close = nullptr;
};

} // namespace sp::ui
