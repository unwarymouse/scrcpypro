#include "sp/ui/DualSessionPage.h"

#include "sp/ui/VideoView.h"

#include <QHBoxLayout>

namespace sp::ui {

namespace {

void setHorizontalPolicy(QWidget* w, QSizePolicy::Policy policy)
{
    QSizePolicy p = w->sizePolicy();
    p.setHorizontalPolicy(policy);
    w->setSizePolicy(p);
}

} // namespace

DualSessionPage::DualSessionPage(SessionTab* left, SessionTab* right, QWidget* parent)
    : QWidget(parent)
    , m_layout(new QHBoxLayout(this))
    , m_left(left)
    , m_right(right)
    , m_active(left)
{
    m_layout->setContentsMargins(0, 0, 0, 0);
    m_layout->setSpacing(0);
    left->setPane(SessionTab::Pane::Left);
    right->setPane(SessionTab::Pane::Right);
    add(left);
    add(right);
}

void DualSessionPage::add(SessionTab* tab)
{
    setHorizontalPolicy(tab, QSizePolicy::Ignored);   // equal halves, whatever each one's contents ask for
    m_layout->addWidget(tab, 1);
    tab->show();   // a page taken out of a QTabWidget is hidden explicitly
    connect(tab->view(), &VideoView::focusGained, this, [this, tab] { setActiveTab(tab); });
}

void DualSessionPage::setActiveTab(SessionTab* tab)
{
    if (tab == m_active.data() || !contains(tab))
        return;
    m_active = tab;
    emit activeChanged();
}

void DualSessionPage::take(SessionTab* tab)
{
    if (!contains(tab))
        return;
    disconnect(tab->view(), nullptr, this, nullptr);
    m_layout->removeWidget(tab);
    tab->setParent(nullptr);
    setHorizontalPolicy(tab, QSizePolicy::Preferred);   // a plain QWidget's
    tab->setPane(SessionTab::Pane::Single);
    if (tab == m_left.data())
        m_left = nullptr;
    else
        m_right = nullptr;
    if (tab == m_active.data())
        m_active = m_left ? m_left : m_right;
}

} // namespace sp::ui
