#pragma once

#include "sp/session/ScrcpySession.h"

#include <QLabel>
#include <QPointer>
#include <QString>

namespace sp::ui {

class Fonts;

// The session tab's stats readout: a translucent one-line label in the top-left corner of the
// video, "488x1080 · 29.9 fps · 1.21 Mbps · 0 skipped · attempt 0", refreshed from every
// ScrcpySession::statsChanged (once per second) and on state changes (the attempt).
//
// A sibling widget of the VideoView (never drawn inside GL, so the QPainter fallback shows it
// too); it never takes focus or mouse input, so a press over it reaches the view. 0.0 fps is
// normal (the device's encoder stops on a static screen) and looks like any other value.
// Hidden by default; SessionTab shows it. `fonts` may be null (then a fixed monospace font).
class StatsOverlay : public QLabel {
    Q_OBJECT
public:
    StatsOverlay(ScrcpySession* session, Fonts* fonts, QWidget* parent = nullptr);

    static QString format(const ScrcpySession::Stats& stats, int attempt);

public slots:
    void setStats(const sp::ScrcpySession::Stats& stats, int attempt);

private:
    void refresh();   // from the session's current stats() and attempt()

    QPointer<ScrcpySession> m_session;
};

} // namespace sp::ui
