#include "sp/ui/StatsOverlay.h"

#include "sp/ui/Fonts.h"
#include "sp/ui/Theme.h"

#include <QFont>

namespace sp::ui {

StatsOverlay::StatsOverlay(ScrcpySession* session, Fonts* fonts, QWidget* parent)
    : QLabel(parent)
    , m_session(session)
{
    setObjectName(QStringLiteral("statsOverlay"));
    setTextFormat(Qt::PlainText);
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_TransparentForMouseEvents);
    // The margin keeps it off the video's corner; only the border box is painted.
    setStyleSheet(QStringLiteral("QLabel#statsOverlay { color: %1; background: rgba(14, 17, 23, 170);"
                                 " border: 1px solid %2; border-radius: 4px; padding: 2px 6px; margin: 6px; }")
                      .arg(QLatin1String(theme::kTextPri), QLatin1String(theme::kBorder)));
    if (fonts) {
        fonts->reg(this, QStringLiteral("label_sm"));
    } else {
        QFont mono(QStringLiteral("Consolas"));
        mono.setStyleHint(QFont::Monospace);
        setFont(mono);
    }
    hide();
    if (session) {
        connect(session, &ScrcpySession::statsChanged, this,
                [this](const ScrcpySession::Stats& stats) { setStats(stats, m_session ? m_session->attempt() : 0); });
        connect(session, &ScrcpySession::stateChanged, this, &StatsOverlay::refresh);
    }
    refresh();
}

QString StatsOverlay::format(const ScrcpySession::Stats& stats, int attempt)
{
    return QStringLiteral("%1x%2 · %3 fps · %4 Mbps · %5 skipped · attempt %6")
        .arg(qMax(0, stats.size.width()))
        .arg(qMax(0, stats.size.height()))
        .arg(stats.fps, 0, 'f', 1)
        .arg(stats.mbps, 0, 'f', 2)
        .arg(stats.skippedFrames)
        .arg(attempt);
}

void StatsOverlay::setStats(const ScrcpySession::Stats& stats, int attempt)
{
    setText(format(stats, attempt));
}

void StatsOverlay::refresh()
{
    if (m_session)
        setStats(m_session->stats(), m_session->attempt());
    else
        setStats({}, 0);
}

} // namespace sp::ui
