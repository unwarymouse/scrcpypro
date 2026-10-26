#include "sp/ui/MainWindow.h"

#include "sp/Settings.h"
#include "sp/ui/ConsoleWidget.h"
#include "sp/ui/Fonts.h"
#include "sp/ui/Sidebar.h"
#include "sp/ui/Theme.h"

#include <QCloseEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeySequence>
#include <QLabel>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QShortcut>
#include <QSplitter>
#include <QTabBar>
#include <QTabWidget>
#include <QVBoxLayout>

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
    m_tabs->setMovable(false);
    m_console = new ConsoleWidget(fonts, m_tabs);
    m_tabs->addTab(m_console, QStringLiteral("Console"));
    m_tabs->tabBar()->setTabButton(0, QTabBar::RightSide, nullptr);
    m_tabs->tabBar()->setTabButton(0, QTabBar::LeftSide, nullptr);   // macOS puts it on the left
    connect(m_tabs, &QTabWidget::tabCloseRequested, this, [this](int index) {
        if (index > 0)
            emit tabCloseRequested(index);
    });
    connect(m_tabs, &QTabWidget::currentChanged, this, &MainWindow::updateChrome);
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

    auto* title = new QLabel(kAppTitle, header);
    title->setObjectName(QStringLiteral("titleLabel"));
    if (fonts)
        fonts->reg(title, QStringLiteral("title"));
    h->addWidget(title);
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

void MainWindow::setSessionTabDot(QWidget* page, const QColor& dot)
{
    const int index = m_tabs->indexOf(page);
    if (index > 0)
        m_tabs->setTabIcon(index, dotIcon(dot));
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
    if (on)
        showFullScreen();
    else
        showNormal();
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

void MainWindow::closeCurrentTab()
{
    const int index = m_tabs->currentIndex();
    if (index > 0)
        emit tabCloseRequested(index);
}

} // namespace sp::ui
