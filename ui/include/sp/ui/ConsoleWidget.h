#pragma once

#include <QColor>
#include <QString>
#include <QWidget>

class QTextEdit;

namespace sp {
class Settings;
}

namespace sp::ui {

class Fonts;

// The coloured output log: an "output" header with a clear button over a read-only text view.
// Each line is "[hh:mm:ss] " in the ts colour, an optional "[prefix] " in the given colour, then the
// text in its tag colour (detectTag) or, when untagged, the configurable default log colour.
class ConsoleWidget : public QWidget {
    Q_OBJECT
public:
    explicit ConsoleWidget(Fonts* fonts, QWidget* parent = nullptr);

    // Thread-safe: from another thread the write is queued to the GUI thread (order preserved
    // per calling thread); on the widget's own thread it is written immediately.
    void append(const QString& text, const QString& prefix = {}, const QColor& prefixColor = {});

    // Port of the Python _detect_log_tag: "cmd", "error", "warn", "exit_ok", "exit_err", "ping_ok",
    // "ping_fail", "devinfo", "info" or "" (untagged).
    static QString detectTag(const QString& text);

    QString plainText() const;
    void clear();
    void applyLogStyle(const Settings& settings);   // font, wrap mode, default text colour

signals:
    // "Save Log to File..." was chosen. When nothing is connected the widget asks for a file
    // itself (QFileDialog) and writes plainText() there.
    void saveRequested();

private:
    void write(const QString& text, const QString& prefix, const QColor& prefixColor);
    void showContextMenu(const QPoint& pos);
    void copySelection();
    void saveLog();
    void setLogStyle(const QFont& font, bool wordWrap, const QString& color);

    QTextEdit* m_edit = nullptr;
};

} // namespace sp::ui
