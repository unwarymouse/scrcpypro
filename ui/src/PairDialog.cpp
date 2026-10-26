#include "sp/ui/PairDialog.h"

#include "sp/adb/AdbClient.h"
#include "sp/adb/AdbParse.h"
#include "sp/ui/Theme.h"

#include <QCloseEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QVBoxLayout>

namespace sp::ui {

namespace {

constexpr int kPairTimeoutMs = 30000;
constexpr int kConnectTimeoutMs = 10000;
const char* const kDefaultConnectPort = "5555";

QString colorQss(const char* color)
{
    return QStringLiteral("color: %1; background: transparent;").arg(QLatin1String(color));
}

bool validPort(const QString& text)
{
    bool ok = false;
    const int port = text.toInt(&ok);
    return ok && port >= 1 && port <= 65535;
}

// "a.b.c.d:port" (the validator has checked the shape): every octet <= 255, port 1..65535.
bool validAddress(const QString& text)
{
    const QString host = text.section(QLatin1Char(':'), 0, 0);
    for (const QString& octet : host.split(QLatin1Char('.'))) {
        if (octet.toInt() > 255)
            return false;
    }
    return validPort(text.section(QLatin1Char(':'), 1));
}

// adb's own words when it printed any, else why there are none.
QString failureText(const AdbResult& r, int timeoutMs)
{
    if (r.failedToStart)
        return QStringLiteral("adb could not be started");
    if (r.timedOut)
        return QStringLiteral("adb timed out after %1 s").arg(timeoutMs / 1000);
    const QString out = r.combined();
    return out.isEmpty() ? QStringLiteral("adb exited with code %1").arg(r.exitCode) : out;
}

} // namespace

PairDialog::PairDialog(AdbClient* adb, QWidget* parent)
    : QDialog(parent)
    , m_adb(adb)
{
    build();
    setStage(Stage::Idle);
}

void PairDialog::build()
{
    setWindowTitle(QStringLiteral("Pair new device"));
    setMinimumWidth(440);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 14);
    root->setSpacing(8);

    auto* heading = new QLabel(QStringLiteral("PAIR WITH PAIRING CODE"), this);
    heading->setStyleSheet(colorQss(theme::kAccent));
    QFont bold = heading->font();
    bold.setBold(true);
    heading->setFont(bold);
    root->addWidget(heading);

    auto* help = new QLabel(QStringLiteral("On the phone (Android 11 or newer): Settings → Developer options → "
                                           "Wireless debugging → Pair device with pairing code. Enter the "
                                           "IP address & port and the Wi-Fi pairing code it shows."),
                            this);
    help->setWordWrap(true);
    help->setStyleSheet(colorQss(theme::kTextSec));
    root->addWidget(help);

    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(6);
    auto addRow = [&](int row, const QString& label, QLineEdit* edit) {
        auto* l = new QLabel(label, this);
        l->setStyleSheet(colorQss(theme::kTextSec));
        l->setBuddy(edit);
        edit->setMinimumHeight(30);
        grid->addWidget(l, row, 0);
        grid->addWidget(edit, row, 1);
    };

    m_address = new QLineEdit(this);
    m_address->setObjectName(QStringLiteral("pairAddressEdit"));
    m_address->setAccessibleName(QStringLiteral("Pairing IP address and port"));
    m_address->setPlaceholderText(QStringLiteral("192.168.1.50:37123"));
    m_address->setValidator(new QRegularExpressionValidator(
        QRegularExpression(QStringLiteral(R"(^\d{1,3}(\.\d{1,3}){3}:\d{1,5}$)")), m_address));
    addRow(0, QStringLiteral("Pairing &address"), m_address);

    m_code = new QLineEdit(this);
    m_code->setObjectName(QStringLiteral("pairCodeEdit"));
    m_code->setAccessibleName(QStringLiteral("Wi-Fi pairing code"));
    m_code->setPlaceholderText(QStringLiteral("6 digits"));
    m_code->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral(R"(^\d{6}$)")), m_code));
    addRow(1, QStringLiteral("Pairing &code"), m_code);

    m_port = new QLineEdit(QString::fromLatin1(kDefaultConnectPort), this);
    m_port->setObjectName(QStringLiteral("connectPortEdit"));
    m_port->setAccessibleName(QStringLiteral("Connect port"));
    m_port->setPlaceholderText(QString::fromLatin1(kDefaultConnectPort));
    m_port->setToolTip(QStringLiteral("The port of \"IP address & port\" on the Wireless debugging screen itself "
                                      "(not the pairing port)"));
    m_port->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral(R"(^\d{1,5}$)")), m_port));
    addRow(2, QStringLiteral("Connect &port"), m_port);
    grid->setColumnStretch(1, 1);
    root->addLayout(grid);

    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("statusLabel"));
    m_status->setTextFormat(Qt::PlainText);   // adb output is never rich text
    m_status->setWordWrap(true);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);   // adb's error can be copied
    m_status->setMinimumHeight(36);
    root->addWidget(m_status);

    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    m_close = new QPushButton(QStringLiteral("Cancel"), this);
    m_close->setObjectName(QStringLiteral("ghost"));
    m_close->setAutoDefault(false);
    m_close->setMinimumHeight(32);
    connect(m_close, &QPushButton::clicked, this, [this] {
        if (m_stage == Stage::Done)
            accept();
        else
            reject();
    });
    buttons->addWidget(m_close);
    m_primary = new QPushButton(QStringLiteral("Pair"), this);
    m_primary->setObjectName(QStringLiteral("primary"));
    m_primary->setDefault(true);
    m_primary->setMinimumHeight(32);
    m_primary->setMinimumWidth(96);
    connect(m_primary, &QPushButton::clicked, this, &PairDialog::onPrimaryClicked);
    buttons->addWidget(m_primary);
    root->addLayout(buttons);

    for (QLineEdit* e : {m_address, m_code, m_port})
        connect(e, &QLineEdit::textChanged, this, &PairDialog::updateButtons);
}

QString PairDialog::pairedEndpoint() const
{
    return m_endpoint;
}

bool PairDialog::isBusy() const
{
    return m_stage == Stage::Pairing || m_stage == Stage::Connecting;
}

void PairDialog::reject()
{
    if (!isBusy())
        QDialog::reject();
}

void PairDialog::closeEvent(QCloseEvent* event)
{
    if (isBusy()) {
        event->ignore();
        return;
    }
    QDialog::closeEvent(event);
}

QString PairDialog::pairingHost() const
{
    return m_address->text().section(QLatin1Char(':'), 0, 0);
}

bool PairDialog::inputsValid() const
{
    return m_address->hasAcceptableInput() && validAddress(m_address->text()) && m_code->hasAcceptableInput()
           && m_port->hasAcceptableInput() && validPort(m_port->text());
}

void PairDialog::updateButtons()
{
    const bool portOk = m_port->hasAcceptableInput() && validPort(m_port->text());
    m_primary->setEnabled((m_stage == Stage::Idle && inputsValid()) || (m_stage == Stage::PairedIdle && portOk));
    m_close->setEnabled(!isBusy());
}

void PairDialog::setStage(Stage stage)
{
    m_stage = stage;
    m_address->setEnabled(stage == Stage::Idle);
    m_code->setEnabled(stage == Stage::Idle);
    m_port->setEnabled(stage == Stage::Idle || stage == Stage::PairedIdle);
    m_primary->setText(stage == Stage::Idle || stage == Stage::Pairing ? QStringLiteral("Pair") : QStringLiteral("Connect"));
    m_close->setText(stage == Stage::Done ? QStringLiteral("Close") : QStringLiteral("Cancel"));
    updateButtons();
}

void PairDialog::setStatus(const QString& text, const char* color)
{
    m_status->setText(text);
    m_status->setStyleSheet(colorQss(color));
}

void PairDialog::onPrimaryClicked()
{
    if (m_stage == Stage::Idle && inputsValid())
        startPair();
    else if (m_stage == Stage::PairedIdle && m_port->hasAcceptableInput() && validPort(m_port->text()))
        startConnect();
}

void PairDialog::startPair()
{
    const QStringList args{QStringLiteral("pair"), m_address->text(), m_code->text()};
    setStage(Stage::Pairing);
    setStatus(QStringLiteral("Pairing…"), theme::kTextSec);
    // The console shows the command with the code masked; adb gets the real one.
    emit log(QStringLiteral("$ ") + m_adb->displayCommand({args.at(0), args.at(1), QStringLiteral("******")}));
    QPointer<PairDialog> self(this);
    m_adb->run(args, kPairTimeoutMs, [self](const AdbResult& r) {
        if (self)
            self->onPairDone(r);
    });
}

void PairDialog::onPairDone(const AdbResult& r)
{
    if (!r.failedToStart && !r.timedOut && adbparse::pairSucceeded(r.combined())) {
        startConnect();
        return;
    }
    setStage(Stage::Idle);
    setStatus(QStringLiteral("Pairing failed: %1").arg(failureText(r, kPairTimeoutMs)), theme::kWarn);
}

void PairDialog::startConnect()
{
    const QString endpoint = pairingHost() + QLatin1Char(':') + QString::number(m_port->text().toInt());
    const QStringList args{QStringLiteral("connect"), endpoint};
    setStage(Stage::Connecting);
    setStatus(QStringLiteral("Paired · connecting…"), theme::kTextSec);
    emit log(QStringLiteral("$ ") + m_adb->displayCommand(args));
    QPointer<PairDialog> self(this);
    m_adb->run(args, kConnectTimeoutMs, [self, endpoint](const AdbResult& r) {
        if (self)
            self->onConnectDone(endpoint, r);
    });
}

void PairDialog::onConnectDone(const QString& endpoint, const AdbResult& r)
{
    // `adb connect` can exit 0 after "failed to connect": only its "connected to" line counts.
    if (!r.failedToStart && !r.timedOut && adbparse::connectSucceeded(r.combined())) {
        m_endpoint = endpoint;
        setStage(Stage::Done);
        setStatus(QStringLiteral("Connected"), theme::kAccent);
        emit paired(endpoint);
        return;
    }
    setStage(Stage::PairedIdle);
    setStatus(QStringLiteral("Paired, but the connect failed: %1\nEnter the port of \"IP address & port\" on the "
                             "phone's Wireless debugging screen (not the pairing port) and press Connect.")
                  .arg(failureText(r, kConnectTimeoutMs)),
              theme::kWarn);
}

} // namespace sp::ui
