#pragma once

#include <QColor>
#include <QFrame>
#include <QPoint>
#include <QString>

class QContextMenuEvent;
class QMouseEvent;

namespace sp::ui {

class Fonts;

// What the sidebar shows for one device. `id` is what Sidebar's signals carry; serialOrEndpoint
// is the adb serial ("ip:port" for wireless devices) and fills the manual-connection entries.
struct SidebarDevice {
    QString id;
    QString title;
    QString subtitle;
    QString serialOrEndpoint;
    bool online = false;
    bool connected = false;
    QColor sessionColor;   // the session label colour while connected
};

// One clickable row of the sidebar's DEVICES card (_make_device_row / _row_qss of the Python
// launcher): a dot (accent = online, muted = offline), the title, a muted subtitle and, while a
// session is open, a "LIVE" badge in the session colour; a selected row gets the accent fill and
// border. A left press emits clicked(); a right click emits menuRequested().
class DeviceRow : public QFrame {
    Q_OBJECT
public:
    // `fonts` may be null (no font roles registered).
    explicit DeviceRow(const SidebarDevice& device, Fonts* fonts, QWidget* parent = nullptr);

    const SidebarDevice& device() const { return m_device; }
    QString id() const { return m_device.id; }

    bool isSelected() const { return m_selected; }
    void setSelected(bool selected);

    // The row's stylesheet: accent-dim fill and accent border when selected.
    static QString rowQss(bool selected);

signals:
    void clicked(const QString& id);
    void menuRequested(const QString& id, const QPoint& globalPos);

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;

private:
    SidebarDevice m_device;
    bool m_selected = false;
};

} // namespace sp::ui
