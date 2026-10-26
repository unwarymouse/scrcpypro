#include "sp/ui/FloatingSessionWindow.h"

#include "sp/session/ScrcpySession.h"
#include "sp/ui/SessionTab.h"
#include "sp/ui/Theme.h"

#include <QCloseEvent>
#include <QKeySequence>
#include <QShortcut>

namespace sp::ui {

namespace {

const QSize kMinimumSize(320, 360);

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

    const QSize size = tab->size();   // what it had in the main window, before the reparent
    setCentralWidget(tab);
    tab->show();   // a page taken out of a QTabWidget is hidden explicitly
    resize(size.expandedTo(kMinimumSize));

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
