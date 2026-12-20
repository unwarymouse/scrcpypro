#include "sp/ui/FloatingSessionWindow.h"

#include "sp/session/ScrcpySession.h"
#include "sp/ui/SessionTab.h"
#include "sp/ui/Theme.h"
#include "sp/ui/VideoView.h"

#include <QCloseEvent>
#include <QKeySequence>
#include <QShortcut>

#include <algorithm>

namespace sp::ui {

namespace {

const QSize kMinimumSize(320, 360);
constexpr int kMinInitialViewWidth = 280;   // a window for a landscape-less video still has room
constexpr int kMaxInitialWidthNoVideo = 900;

// The tab's height; the button column plus the width the video needs at the view's height, within
// the limits above.
QSize initialSize(SessionTab* tab)
{
    QSize size = tab->size();
    const QSize video = tab->view()->presentedFrameSize();
    const int viewHeight = tab->view()->height();
    const int column = std::max(0, size.width() - tab->view()->width());
    int width = std::min(size.width(), kMaxInitialWidthNoVideo);
    if (video.width() > 0 && video.height() > 0 && viewHeight > 0)
        width = std::min(size.width(),
                         column + std::max(kMinInitialViewWidth, viewHeight * video.width() / video.height()));
    size.setWidth(width);
    return size.expandedTo(kMinimumSize);
}

} // namespace

FloatingSessionWindow::FloatingSessionWindow(SessionTab* tab, QWidget* parent)
    : QMainWindow(parent)
    , m_tab(tab)
{
    QString device = tab->windowTitle();
    if (device.isEmpty() && tab->session())
        device = tab->session()->serial();
    setWindowTitle(QStringLiteral("%1 — scrcpy pro").arg(device));
    setWindowIcon(theme::appIcon());

    const QSize size = initialSize(tab);   // from its size in the main window, before the reparent
    setCentralWidget(tab);
    tab->show();   // a page taken out of a QTabWidget is hidden explicitly
    resize(size);

    connect(tab, &SessionTab::dockRequested, this, &FloatingSessionWindow::dockRequested);
    connect(tab, &SessionTab::fullscreenRequested, this, &FloatingSessionWindow::setFullscreenMode);
    auto* f11 = new QShortcut(QKeySequence(Qt::Key_F11), this);
    connect(f11, &QShortcut::activated, this, [this] {
        if (m_tab)
            m_tab->setFullscreen(!m_tab->isFullscreen());   // -> fullscreenRequested -> this window
    });
}

SessionTab* FloatingSessionWindow::takeTab()
{
    SessionTab* tab = m_tab;
    if (!tab)
        return nullptr;
    disconnect(tab, nullptr, this, nullptr);
    tab->setFullscreen(false);   // the toolbar comes back; this window is going anyway
    takeCentralWidget();
    tab->setParent(nullptr);
    m_tab = nullptr;
    return tab;
}

void FloatingSessionWindow::showAt(const QPoint& topLeft, const QRect& available)
{
    move(topLeft);
    fitInto(available);
    show();
    fitInto(available);   // the window manager's frame is known now
}

void FloatingSessionWindow::fitInto(const QRect& available)
{
    if (!available.isValid())
        return;
    const QSize margins = frameGeometry().size() - size();
    const QSize capped = size().boundedTo(available.size() - margins);
    if (capped != size())
        resize(capped);
    const QRect frame = frameGeometry();
    const int x = std::clamp(frame.left(), available.left(), std::max(available.left(), available.right() + 1 - frame.width()));
    const int y = std::clamp(frame.top(), available.top(), std::max(available.top(), available.bottom() + 1 - frame.height()));
    if (QPoint(x, y) != frame.topLeft())
        move(x, y);
}

void FloatingSessionWindow::closeEvent(QCloseEvent* event)
{
    event->ignore();   // re-dock, never stop the session
    emit dockRequested();
}

void FloatingSessionWindow::setFullscreenMode(bool on)
{
    if (on == isFullScreen())
        return;
    if (on) {
        m_wasMaximized = isMaximized();
        showFullScreen();
    } else if (m_wasMaximized) {
        showMaximized();
    } else {
        showNormal();
    }
}

} // namespace sp::ui
