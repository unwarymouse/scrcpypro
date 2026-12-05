#include "sp/ui/MainWindow.h"

#include "sp/Settings.h"
#include "sp/ui/ConsoleWidget.h"
#include "sp/ui/Fonts.h"
#include "sp/ui/Sidebar.h"
#include "sp/ui/Theme.h"

#include <QCloseEvent>
#include <QCoreApplication>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeySequence>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QShortcut>
#include <QSplitter>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace sp::ui {

namespace {

const QString kAppTitle = QStringLiteral("scrcpy pro");

QString dotStyle(const QColor& color)
{
    return QStringLiteral("color: %1; background: transparent;").arg(color.name());
}

QIcon dotIcon(const QColor& color)
{
    QPixmap pm(12, 12);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(color.isValid() ? color : QColor(theme::kMuted));
    p.drawEllipse(QRectF(1.5, 1.5, 9, 9));
    return QIcon(pm);
}

} // namespace

MainWindow::MainWindow(Settings* settings, Fonts* fonts, QWidget* parent)
    : QMainWindow(parent)
    , m_settings(settings)
{
    setWindowTitle(kAppTitle);
    setWindowIcon(theme::appIcon());
    resize(1100, 720);
    setMinimumSize(740, 520);

    auto* central = new QWidget(this);
    auto* v = new QVBoxLayout(central);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);

    m_splitter = new QSplitter(Qt::Horizontal, central);
    m_splitter->setObjectName(QStringLiteral("mainSplitter"));
    m_splitter->setChildrenCollapsible(false);
    m_splitter->setHandleWidth(1);

    m_sidebar = new Sidebar(fonts, m_splitter);
    m_splitter->addWidget(m_sidebar);

    auto* right = new QWidget(m_splitter);
    auto* rv = new QVBoxLayout(right);
    rv->setContentsMargins(0, 0, 0, 0);
    rv->setSpacing(0);
    m_header = buildHeader(fonts);
    rv->addWidget(m_header);

    m_tabs = new QTabWidget(right);
    m_tabs->setObjectName(QStringLiteral("sessionTabs"));
    m_tabs->setDocumentMode(true);
    m_tabs->setTabsClosable(true);
    m_tabs->setMovable(true);   // session tabs only: the Console stays first (eventFilter, keepConsoleFirst)
    m_console = new ConsoleWidget(fonts, m_tabs);
    m_tabs->addTab(m_console, QStringLiteral("Console"));
    m_tabs->tabBar()->setTabButton(0, QTabBar::RightSide, nullptr);
    m_tabs->tabBar()->setTabButton(0, QTabBar::LeftSide, nullptr);   // macOS puts it on the left
    connect(m_tabs, &QTabWidget::tabCloseRequested, this, [this](int index) {
        if (index > 0)
            emit tabCloseRequested(index);
    });
    connect(m_tabs, &QTabWidget::currentChanged, this, &MainWindow::updateChrome);
    // After QTabWidget's own tabMoved handler (connected at its construction): the pages follow.
    connect(m_tabs->tabBar(), &QTabBar::tabMoved, this, &MainWindow::keepConsoleFirst);
    connect(m_tabs, &QTabWidget::tabBarDoubleClicked, this, [this](int index) {
        if (index <= 0)
            return;
        // Queued: the receiver removes the tab, which must not happen inside the tab bar's handler.
        QPointer<QWidget> page(m_tabs->widget(index));
        QTimer::singleShot(0, this, [this, page] {
            const int at = page ? m_tabs->indexOf(page) : -1;
            if (at > 0)
                emit detachRequested(at);
        });
    });
    m_tabs->tabBar()->installEventFilter(this);
    rv->addWidget(m_tabs, 1);

    m_splitter->addWidget(right);
    m_splitter->setStretchFactor(0, 0);
    m_splitter->setStretchFactor(1, 1);
    v->addWidget(m_splitter, 1);
    m_statusBar = buildStatusBar(fonts);
    v->addWidget(m_statusBar);
    setCentralWidget(central);

    // F5/F6 are the Sidebar's own shortcuts; binding them here too would make them ambiguous.
    auto* f11 = new QShortcut(QKeySequence(Qt::Key_F11), this);
    connect(f11, &QShortcut::activated, this, &MainWindow::toggleFullscreen);
    auto* ctrlW = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_W), this);
    connect(ctrlW, &QShortcut::activated, this, &MainWindow::closeCurrentTab);

    if (m_settings) {
        if (!m_settings->windowGeometry.isEmpty()) {
            restoreGeometry(m_settings->windowGeometry);   // Qt keeps it on a visible screen
            m_fullscreen = isFullScreen();   // saved in full screen: F11 must leave it, not be a no-op
        }
        if (!m_settings->splitterState.isEmpty())
            m_splitter->restoreState(m_settings->splitterState);
    }
}

QWidget* MainWindow::buildHeader(Fonts* fonts)
{
    auto* header = new QFrame(this);
    header->setObjectName(QStringLiteral("header"));
    header->setFixedHeight(54);
    auto* h = new QHBoxLayout(header);
    h->setContentsMargins(18, 0, 16, 0);
    h->setSpacing(10);

    m_statusDot = new QLabel(QStringLiteral("●"), header);
    m_statusDot->setObjectName(QStringLiteral("statusDot"));
    m_statusDot->setStyleSheet(dotStyle(QColor(theme::kMuted)));
    h->addWidget(m_statusDot);

    m_titleLabel = new QLabel(kAppTitle, header);
    m_titleLabel->setObjectName(QStringLiteral("titleLabel"));
    if (fonts)
        fonts->reg(m_titleLabel, QStringLiteral("title"));
    if (m_settings)
        setTitleColor(m_settings->uiFontColor);
    h->addWidget(m_titleLabel);
    h->addStretch(1);

    m_statusLabel = new QLabel(QStringLiteral("idle"), header);
    m_statusLabel->setObjectName(QStringLiteral("statusLabel"));
    m_statusLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(QLatin1String(theme::kTextSec)));
    if (fonts)
        fonts->reg(m_statusLabel, QStringLiteral("status"));
    h->addWidget(m_statusLabel);

    auto* settingsButton = new QPushButton(QStringLiteral("⚙  Settings"), header);
    settingsButton->setObjectName(QStringLiteral("settingsButton"));
    settingsButton->setStyleSheet(QStringLiteral("QPushButton { color: %1; }").arg(QLatin1String(theme::kTextSec)));
    if (fonts)
        fonts->reg(settingsButton, QStringLiteral("label_sm"));
    connect(settingsButton, &QPushButton::clicked, this, &MainWindow::settingsRequested);
    h->addSpacing(8);
    h->addWidget(settingsButton);
    return header;
}

QWidget* MainWindow::buildStatusBar(Fonts* fonts)
{
    auto* bar = new QFrame(this);
    bar->setObjectName(QStringLiteral("statusbar"));
    bar->setFixedHeight(26);
    auto* h = new QHBoxLayout(bar);
    h->setContentsMargins(12, 0, 12, 0);
    m_barLabel = new QLabel(QStringLiteral("Ready — detect devices or enter an IP to connect manually."), bar);
    m_barLabel->setObjectName(QStringLiteral("statusBarLabel"));
    m_barLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(QLatin1String(theme::kTextSec)));
    if (fonts)
        fonts->reg(m_barLabel, QStringLiteral("label_sm"));
    h->addWidget(m_barLabel);
    h->addStretch(1);
    return bar;
}

int MainWindow::addSessionTab(QWidget* page, const QString& title, const QColor& dot)
{
    const int index = m_tabs->addTab(page, dotIcon(dot), title);
    m_tabs->setCurrentIndex(index);
    return index;
}

int MainWindow::insertSessionTab(int index, QWidget* page, const QString& title, const QColor& dot)
{
    const int at = m_tabs->insertTab(std::max(1, index), page, dotIcon(dot), title);
    m_tabs->setCurrentIndex(at);
    return at;
}

void MainWindow::setSessionTabDot(QWidget* page, const QColor& dot)
{
    const int index = m_tabs->indexOf(page);
    if (index > 0)
        m_tabs->setTabIcon(index, dotIcon(dot));
}

void MainWindow::setTitleColor(const QString& color)
{
    m_titleLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(color));
}

void MainWindow::setStatus(const QString& text, const QColor& dot)
{
    m_statusDot->setStyleSheet(dotStyle(dot));
    m_statusLabel->setText(text);
    m_barLabel->setText(text);
}

void MainWindow::setTitleForSessions(int n, const QString& singleIp)
{
    if (n <= 0)
        setWindowTitle(kAppTitle);
    else if (n == 1)
        setWindowTitle(QStringLiteral("%1 — %2").arg(kAppTitle, singleIp));
    else
        setWindowTitle(QStringLiteral("%1 — %2 devices").arg(kAppTitle).arg(n));
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    if (m_settings) {   // the receiver of quitRequested() saves the settings (once, with its own fields)
        m_settings->windowGeometry = saveGeometry();
        m_settings->splitterState = m_splitter->saveState();
    }
    emit quitRequested();
    event->accept();
}

void MainWindow::toggleFullscreen()
{
    setFullscreenMode(!m_fullscreen);
}

void MainWindow::setFullscreenMode(bool on)
{
    if (on == m_fullscreen)
        return;
    m_fullscreen = on;
    if (on) {
        m_wasMaximized = isMaximized();   // showFullScreen() drops the maximised state
        showFullScreen();
    } else if (m_wasMaximized) {
        showMaximized();
    } else {
        showNormal();
    }
    updateChrome();
    emit fullscreenToggled();
}

void MainWindow::updateChrome()
{
    if (!m_statusBar)
        return;   // still constructing
    const bool chrome = !(m_fullscreen && m_tabs->currentIndex() > 0);
    m_sidebar->setVisible(chrome);
    m_header->setVisible(chrome);
    m_tabs->tabBar()->setVisible(chrome);
    m_statusBar->setVisible(chrome);
}

void MainWindow::keepConsoleFirst()
{
    const int at = m_tabs->indexOf(m_console);
    if (at > 0)
        m_tabs->tabBar()->moveTab(at, 0);   // re-enters once with the Console at 0
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event)
{
    QTabBar* bar = m_tabs ? m_tabs->tabBar() : nullptr;
    if (!bar || watched != bar)
        return QMainWindow::eventFilter(watched, event);
    switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick: {   // a double-click also reaches QTabBar's press handler
        auto* me = static_cast<QMouseEvent*>(event);
        const QPoint pos = me->position().toPoint();
        const int index = bar->tabAt(pos);
        if (me->button() == Qt::MiddleButton) {
            m_middlePressIndex = index;
            return true;
        }
        if (me->button() != Qt::LeftButton)
            break;
        m_grabOffset = -1;
        if (index == 0) {   // the Console: selected, never dragged
            m_tabs->setCurrentIndex(0);
            return true;
        }
        if (index > 0)
            m_grabOffset = pos.x() - bar->tabRect(index).left();
        break;
    }
    case QEvent::MouseMove: {
        auto* me = static_cast<QMouseEvent*>(event);
        if (m_reposting || m_grabOffset < 0 || !(me->buttons() & Qt::LeftButton))
            break;
        // QTabBar draws the dragged tab at mouse x - grab offset and slides it past a neighbour
        // its left edge enters: keep that edge right of the Console.
        const qreal minX = bar->tabRect(0).right() + 1 + m_grabOffset;
        if (me->position().x() >= minX)
            break;
        const QPointF local(minX, me->position().y());
        QMouseEvent clamped(QEvent::MouseMove, local, me->globalPosition() + (local - me->position()), me->button(),
                            me->buttons(), me->modifiers());
        m_reposting = true;
        QCoreApplication::sendEvent(bar, &clamped);
        m_reposting = false;
        return true;
    }
    case QEvent::MouseButtonRelease: {
        auto* me = static_cast<QMouseEvent*>(event);
        if (me->button() == Qt::MiddleButton) {
            const int index = bar->tabAt(me->position().toPoint());
            const int pressed = std::exchange(m_middlePressIndex, -1);
            if (index > 0 && index == pressed)
                emit tabCloseRequested(index);
            return true;
        }
        if (me->button() == Qt::LeftButton)
            m_grabOffset = -1;
        break;
    }
    default: break;
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::closeCurrentTab()
{
    const int index = m_tabs->currentIndex();
    if (index > 0)
        emit tabCloseRequested(index);
}

} // namespace sp::ui
