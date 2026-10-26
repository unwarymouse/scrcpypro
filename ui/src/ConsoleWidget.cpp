#include "sp/ui/ConsoleWidget.h"

#include "sp/Settings.h"
#include "sp/ui/Fonts.h"
#include "sp/ui/Theme.h"

#include <QAction>
#include <QClipboard>
#include <QDateTime>
#include <QFileDialog>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMetaMethod>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollBar>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QThread>
#include <QTime>
#include <QVBoxLayout>

namespace sp::ui {

namespace {

bool containsAny(const QString& haystack, std::initializer_list<QStringView> needles)
{
    for (QStringView n : needles) {
        if (haystack.contains(n))
            return true;
    }
    return false;
}

QTextCharFormat colourFormat(const QColor& color)
{
    QTextCharFormat fmt;
    if (color.isValid())
        fmt.setForeground(color);
    return fmt;   // an empty format follows the widget's (configurable) default text colour
}

} // namespace

ConsoleWidget::ConsoleWidget(Fonts* fonts, QWidget* parent)
    : QWidget(parent)
{
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto* panel = new QFrame(this);
    panel->setObjectName("logpanel");
    auto* lv = new QVBoxLayout(panel);
    lv->setContentsMargins(0, 0, 0, 0);
    lv->setSpacing(0);

    auto* header = new QFrame(panel);
    header->setObjectName("loghdr");
    header->setFixedHeight(32);
    auto* lh = new QHBoxLayout(header);
    lh->setContentsMargins(12, 0, 8, 0);
    auto* title = new QLabel(QStringLiteral("output"), header);
    title->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(QLatin1String(theme::kMuted)));
    lh->addWidget(title);
    lh->addStretch(1);
    auto* clearButton = new QPushButton(QStringLiteral("clear"), header);
    clearButton->setObjectName("ghost");
    clearButton->setFixedHeight(20);
    connect(clearButton, &QPushButton::clicked, this, &ConsoleWidget::clear);
    lh->addWidget(clearButton);
    lv->addWidget(header);

    m_edit = new QTextEdit(panel);
    m_edit->setReadOnly(true);
    m_edit->document()->setMaximumBlockCount(20000);   // the oldest lines go first; a long session stays bounded
    m_edit->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_edit, &QTextEdit::customContextMenuRequested, this, &ConsoleWidget::showContextMenu);
    lv->addWidget(m_edit, 1);
    outer->addWidget(panel);

    if (fonts) {
        fonts->reg(title, QStringLiteral("label_sm"));
        fonts->reg(clearButton, QStringLiteral("label_sm"));
    }
    const Settings defaults{QString()};   // only its default values are read
    setLogStyle(fonts ? fonts->font(QStringLiteral("log")) : QFont(defaults.logFontFamily, defaults.logFontSize),
                defaults.wordWrap, defaults.logFontColor);
}

void ConsoleWidget::append(const QString& text, const QString& prefix, const QColor& prefixColor)
{
    if (QThread::currentThread() == thread()) {
        write(text, prefix, prefixColor);
        return;
    }
    // Posted events from one thread are delivered in order, so a worker's lines keep their order.
    QMetaObject::invokeMethod(
        this, [this, text, prefix, prefixColor] { write(text, prefix, prefixColor); }, Qt::QueuedConnection);
}

QString ConsoleWidget::detectTag(const QString& text)
{
    const QString t = text.trimmed();
    const QString tl = t.toLower();
    if (t.startsWith(QLatin1Char('$')))
        return QStringLiteral("cmd");
    if (containsAny(tl, {u"error", u"failed", u"failure", u"critical"}))
        return QStringLiteral("error");
    if (tl.contains(u"warn"))   // also covers "warning"
        return QStringLiteral("warn");
    if (tl.contains(u"exited") && tl.contains(u"code 0"))
        return QStringLiteral("exit_ok");
    if (tl.contains(u"exited") && tl.contains(u"code"))
        return QStringLiteral("exit_err");
    if (tl.contains(u"ping") && tl.contains(u"→ ok"))
        return QStringLiteral("ping_ok");
    if (tl.contains(u"ping") && tl.contains(u"no response"))
        return QStringLiteral("ping_fail");
    // The Python tested the *stripped* line for the two-space indent, so this rule never fired
    // there; the indent is checked on the raw line here, as intended.
    if (text.startsWith(QLatin1String("  ")) && containsAny(t, {u"·", u"\U0001F50B", u"Android"}))
        return QStringLiteral("devinfo");
    if (containsAny(tl, {u"found", u"selected", u"connected", u"saved", u"info"}))
        return QStringLiteral("info");
    return {};
}

QString ConsoleWidget::plainText() const
{
    return m_edit->toPlainText();
}

void ConsoleWidget::clear()
{
    m_edit->clear();
}

void ConsoleWidget::applyLogStyle(const Settings& settings)
{
    setLogStyle(QFont(settings.logFontFamily, settings.logFontSize), settings.wordWrap, settings.logFontColor);
}

void ConsoleWidget::setLogStyle(const QFont& font, bool wordWrap, const QString& color)
{
    m_edit->setFont(font);
    m_edit->setLineWrapMode(wordWrap ? QTextEdit::WidgetWidth : QTextEdit::NoWrap);
    // Default (untagged) text colour follows this; tagged spans override it.
    m_edit->setStyleSheet(
        QStringLiteral("QTextEdit { background: %1; border: 0; color: %2; selection-background-color: %3; }")
            .arg(QLatin1String(theme::kBgLog), color, QLatin1String(theme::kAccentDim)));
}

void ConsoleWidget::write(const QString& text, const QString& prefix, const QColor& prefixColor)
{
    // A document cursor (not the view's) so a user's selection survives new lines.
    QTextCursor cursor(m_edit->document());
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(QStringLiteral("[%1] ").arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss"))),
                      colourFormat(theme::tagColor(QStringLiteral("ts"))));
    if (!prefix.isEmpty())
        cursor.insertText(QStringLiteral("[%1] ").arg(prefix), colourFormat(prefixColor));
    cursor.insertText(text + QLatin1Char('\n'), colourFormat(theme::tagColor(detectTag(text))));

    QScrollBar* sb = m_edit->verticalScrollBar();
    sb->setValue(sb->maximum());
}

void ConsoleWidget::showContextMenu(const QPoint& pos)
{
    QMenu menu(this);
    QAction* copy = menu.addAction(QStringLiteral("Copy to Clipboard"));
    copy->setEnabled(m_edit->textCursor().hasSelection());
    connect(copy, &QAction::triggered, this, &ConsoleWidget::copySelection);
    menu.addSeparator();
    connect(menu.addAction(QStringLiteral("Save Log to File…")), &QAction::triggered, this, &ConsoleWidget::saveLog);
    menu.addSeparator();
    connect(menu.addAction(QStringLiteral("Clear Log")), &QAction::triggered, this, &ConsoleWidget::clear);
    // QTextEdit reports the position in its viewport's coordinates.
    menu.exec(m_edit->viewport()->mapToGlobal(pos));
}

void ConsoleWidget::copySelection()
{
    // selectedText() uses U+2029 (paragraph separator) for line breaks.
    const QString text = m_edit->textCursor().selectedText().replace(QChar(0x2029), QLatin1Char('\n'));
    if (!text.isEmpty())
        QGuiApplication::clipboard()->setText(text);
}

void ConsoleWidget::saveLog()
{
    if (isSignalConnected(QMetaMethod::fromSignal(&ConsoleWidget::saveRequested))) {
        emit saveRequested();
        return;
    }
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd_HH-mm-ss"));
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("Save log"),
                                                      QStringLiteral("log-%1.txt").arg(stamp),
                                                      QStringLiteral("Text files (*.txt);;All files (*.*)"));
    if (path.isEmpty())
        return;
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly | QIODevice::Text) && file.write(plainText().toUtf8()) >= 0 && file.commit())
        append(QStringLiteral("Log saved → %1").arg(path));
    else
        append(QStringLiteral("ERROR saving log: %1").arg(file.errorString()));
}

} // namespace sp::ui
