#include "sp/ui/Toast.h"

#include "sp/ui/Theme.h"

#include <QFrame>
#include <QGuiApplication>
#include <QLabel>
#include <QList>
#include <QScreen>
#include <QTimer>
#include <QVBoxLayout>

namespace sp::ui {

namespace {

constexpr int kW = 320, kH = 84;
constexpr int kGap = 8, kMargin = 16;

QList<Toast*>& active()
{
    static QList<Toast*> list;   // oldest first: slot 0 is the bottom one
    return list;
}

QFont toastFont(int size, bool bold = false)
{
    QFont f(QStringLiteral("Consolas"), size);
    f.setBold(bold);
    return f;
}

} // namespace

void Toast::show(const QString& title, const QString& message, int ms)
{
    auto* toast = new Toast(title, message);
    active().append(toast);
    restack();
    toast->QWidget::show();
    QTimer::singleShot(ms, toast, &Toast::dismiss);
}

Toast::Toast(const QString& title, const QString& message)
    : QWidget(nullptr, Qt::FramelessWindowHint | Qt::Tool | Qt::WindowStaysOnTopHint)
{
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_QuitOnClose, false);   // closing the last toast while the window sits in the tray must not quit
    setFixedSize(kW, kH);

    auto* wrap = new QVBoxLayout(this);
    wrap->setContentsMargins(0, 0, 0, 0);

    auto* frame = new QFrame(this);
    frame->setObjectName("toast");
    frame->setStyleSheet(QStringLiteral("QFrame#toast { background: %1; border: 1px solid %2; border-radius: 8px; }")
                             .arg(QLatin1String(theme::kBgPanel), QLatin1String(theme::kAccent)));
    wrap->addWidget(frame);

    auto* inner = new QVBoxLayout(frame);
    inner->setContentsMargins(12, 8, 12, 8);
    inner->setSpacing(2);

    auto* titleLabel = new QLabel(title, frame);
    titleLabel->setTextFormat(Qt::PlainText);   // serials and paths, never rich text
    titleLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(QLatin1String(theme::kAccent)));
    titleLabel->setFont(toastFont(11, true));
    inner->addWidget(titleLabel);

    auto* messageLabel = new QLabel(message, frame);
    messageLabel->setTextFormat(Qt::PlainText);
    messageLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(QLatin1String(theme::kTextSec)));
    messageLabel->setFont(toastFont(10));
    messageLabel->setWordWrap(true);
    inner->addWidget(messageLabel);
}

Toast::~Toast()
{
    if (active().removeAll(this) > 0)
        restack();
}

void Toast::restack()
{
    const QScreen* screen = QGuiApplication::primaryScreen();
    if (!screen)
        return;
    const QRect geo = screen->availableGeometry();
    const QList<Toast*>& toasts = active();
    for (int i = 0; i < toasts.size(); ++i)
        toasts[i]->move(geo.right() - kW - kMargin, geo.bottom() - (kH + kGap) * (i + 1) - kMargin);
}

void Toast::dismiss()
{
    active().removeAll(this);
    restack();
    close();
    deleteLater();
}

} // namespace sp::ui
