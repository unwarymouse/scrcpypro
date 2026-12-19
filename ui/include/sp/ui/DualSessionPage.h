#pragma once

#include "sp/ui/SessionTab.h"

#include <QPointer>
#include <QWidget>

class QHBoxLayout;

namespace sp::ui {

// A dual pane tab's page: two SessionTabs side by side at equal width, the left one's buttons on the
// far left and the right one's on the far right, so the two videos meet in the middle.
//
// The active tab is the one whose video last had the keyboard focus (the left one at first). The
// page reparents the tabs; NativeSessionManager takes them out (take()) before it drops the page.
class DualSessionPage : public QWidget {
    Q_OBJECT
public:
    DualSessionPage(SessionTab* left, SessionTab* right, QWidget* parent = nullptr);

    SessionTab* left() const { return m_left.data(); }
    SessionTab* right() const { return m_right.data(); }
    bool contains(const SessionTab* tab) const { return tab && (tab == m_left.data() || tab == m_right.data()); }
    SessionTab* other(const SessionTab* tab) const { return tab == m_left.data() ? m_right.data() : m_left.data(); }

    SessionTab* activeTab() const { return m_active.data(); }
    void setActiveTab(SessionTab* tab);   // ignored unless it is one of the two; emits activeChanged() on a change

    void take(SessionTab* tab);   // out of the page: parentless, laid out as a single tab again

signals:
    void activeChanged();

private:
    void add(SessionTab* tab);

    QHBoxLayout* m_layout;
    QPointer<SessionTab> m_left, m_right, m_active;
};

} // namespace sp::ui
