#include "sp/Settings.h"
#include "sp/ui/AppPaths.h"
#include "sp/ui/ConsoleWidget.h"
#include "sp/ui/Fonts.h"
#include "sp/ui/Theme.h"
#include "sp/ui/Toast.h"
#include "sp/ui/TrayController.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScreen>
#include <QSlider>
#include <QSystemTrayIcon>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextEdit>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <QtTest>

#include <algorithm>

namespace {

// The offscreen QPA leaves some QPlatformWindow hooks at their defaults, which print
// "This plugin does not support raise()" and similar. That is the test platform talking, not the
// code under test: drop exactly those, forward everything else.
QtMessageHandler g_prevHandler = nullptr;
QStringList* g_caught = nullptr;   // set while a WarningCatcher is alive

void filteringHandler(QtMsgType type, const QMessageLogContext& ctx, const QString& msg)
{
    if (QGuiApplication::platformName() == QLatin1String("offscreen")
        && msg.startsWith(QLatin1String("This plugin does not support ")))
        return;
    if (g_caught && type != QtDebugMsg && type != QtInfoMsg)
        g_caught->append(msg);
    if (g_prevHandler)
        g_prevHandler(type, ctx, msg);
}

// Collects every warning (or worse) Qt emits while alive; they still reach the log too.
class WarningCatcher {
public:
    WarningCatcher() { g_caught = &m_messages; }
    ~WarningCatcher() { g_caught = nullptr; }
    QStringList messages() const { return m_messages; }

private:
    QStringList m_messages;
};

struct Fragment {
    QString text;
    QTextCharFormat format;
};

QList<Fragment> fragments(const QTextEdit* edit)
{
    QList<Fragment> out;
    for (QTextBlock b = edit->document()->begin(); b.isValid(); b = b.next()) {
        for (auto it = b.begin(); !it.atEnd(); ++it) {
            const QTextFragment f = it.fragment();
            if (f.isValid())
                out.append({f.text(), f.charFormat()});
        }
    }
    return out;
}

QStringList nonEmptyLines(const QString& text)
{
    return text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
}

QList<sp::ui::Toast*> visibleToasts()
{
    QList<sp::ui::Toast*> out;
    for (QWidget* w : QApplication::topLevelWidgets()) {
        if (auto* t = qobject_cast<sp::ui::Toast*>(w); t && t->isVisible())
            out.append(t);
    }
    return out;
}

const QRegularExpression kTimestamp(QStringLiteral(R"(^\[\d\d:\d\d:\d\d\] )"));

} // namespace

class ConsoleTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() { g_prevHandler = qInstallMessageHandler(&filteringHandler); }
    void cleanupTestCase() { qInstallMessageHandler(g_prevHandler); }

    // ── theme ───────────────────────────────────────────────────────────────
    void palette_constants_verbatim()
    {
        using namespace sp::ui::theme;
        QCOMPARE(QString(kBgBase), QStringLiteral("#0e1117"));
        QCOMPARE(QString(kBgPanel), QStringLiteral("#161b22"));
        QCOMPARE(QString(kBgInput), QStringLiteral("#1c2128"));
        QCOMPARE(QString(kBgLog), QStringLiteral("#0d1117"));
        QCOMPARE(QString(kAccent), QStringLiteral("#2ea043"));
        QCOMPARE(QString(kAccentDim), QStringLiteral("#1a4a28"));
        QCOMPARE(QString(kMuted), QStringLiteral("#484f58"));
        QCOMPARE(QString(kTextPri), QStringLiteral("#e6edf3"));
        QCOMPARE(QString(kTextSec), QStringLiteral("#8b949e"));
        QCOMPARE(QString(kTextLog), QStringLiteral("#7ee787"));
        QCOMPARE(QString(kWarn), QStringLiteral("#f78166"));
        QCOMPARE(QString(kBorder), QStringLiteral("#30363d"));
        QCOMPARE(QString(kSelected), QStringLiteral("#1e3a24"));
    }

    void tag_colors_and_session_colors()
    {
        using namespace sp::ui::theme;
        QCOMPARE(tagColor("ts"), QColor("#484f58"));
        QCOMPARE(tagColor("cmd"), QColor("#2ea043"));
        QCOMPARE(tagColor("error"), QColor("#f78166"));
        QCOMPARE(tagColor("warn"), QColor("#f0c040"));
        QCOMPARE(tagColor("success"), QColor("#4ade80"));
        QCOMPARE(tagColor("exit_ok"), QColor("#4ade80"));
        QCOMPARE(tagColor("exit_err"), QColor("#f78166"));
        QCOMPARE(tagColor("info"), QColor("#60a5fa"));
        QCOMPARE(tagColor("ping_ok"), QColor("#4ade80"));
        QCOMPARE(tagColor("ping_fail"), QColor("#f0c040"));
        QCOMPARE(tagColor("devinfo"), QColor("#60a5fa"));
        QVERIFY(!tagColor("").isValid());
        QVERIFY(!tagColor("nope").isValid());

        QCOMPARE(sessionColors(), (QStringList{"#38bdf8", "#fb923c", "#a78bfa",
                                               "#f472b6", "#34d399", "#fbbf24"}));
    }

    void contrast_color()
    {
        using sp::ui::theme::contrastColor;
        QCOMPARE(contrastColor("#ffffff"), QStringLiteral("#000000"));
        QCOMPARE(contrastColor("#000000"), QStringLiteral("#ffffff"));
        QCOMPARE(contrastColor("#2ea043"), QStringLiteral("#ffffff"));   // luma 115.3
        QCOMPARE(contrastColor("#fbbf24"), QStringLiteral("#000000"));   // luma 191.2
        QCOMPARE(contrastColor("#808080"), QStringLiteral("#ffffff"));   // luma exactly 128: not > 128
        QCOMPARE(contrastColor("ffffff"), QStringLiteral("#000000"));    // '#' optional
        QCOMPARE(contrastColor("#zzzzzz"), QStringLiteral("#ffffff"));   // malformed -> white
        QCOMPARE(contrastColor(""), QStringLiteral("#ffffff"));
    }

    void app_icon_is_phone_on_green_tile()
    {
        const QIcon icon = sp::ui::theme::appIcon();
        QVERIFY(!icon.isNull());
        const QList<QSize> sizes = icon.availableSizes();
        for (int size : {16, 24, 32, 48, 64, 128, 256})
            QVERIFY2(sizes.contains(QSize(size, size)), qPrintable(QString::number(size)));

        const QImage img = icon.pixmap(QSize(64, 64), 1.0).toImage();
        QCOMPARE(img.size(), QSize(64, 64));
        QCOMPARE(img.pixelColor(0, 0).alpha(), 0);                            // transparent corner
        QCOMPARE(img.pixelColor(32, 9).name(), QStringLiteral("#ffffff"));    // phone body
        QCOMPARE(img.pixelColor(32, 22).name(), QStringLiteral("#0e1117"));   // screen
        const QColor tile = img.pixelColor(6, 32);
        QCOMPARE(tile.alpha(), 255);
        QVERIFY(tile.green() > tile.red() && tile.green() > tile.blue());     // green tile

        // 16 px is the simplified drawing: screen above the dot, phone body at the left edge.
        const QImage small = icon.pixmap(QSize(16, 16), 1.0).toImage();
        QCOMPARE(small.size(), QSize(16, 16));
        QCOMPARE(small.pixelColor(8, 5).name(), QStringLiteral("#0e1117"));
        QCOMPARE(small.pixelColor(4, 8).name(), QStringLiteral("#ffffff"));
    }

    void stylesheet_parses()
    {
        const QString qss = sp::ui::theme::stylesheet();
        for (const char* sel : {"QFrame#panel", "QFrame#header", "QFrame#statusbar", "QFrame#logpanel",
                                "QFrame#loghdr", "QFrame#card", "QFrame#divider", "QPushButton#primary",
                                "QPushButton#ghost", "QPushButton#danger"})
            QVERIFY2(qss.contains(QLatin1String(sel)), sel);
        QVERIFY(!qss.contains(QLatin1Char('@')));   // every placeholder substituted

        WarningCatcher catcher;
        const QString before = qApp->styleSheet();
        qApp->setStyleSheet(qss);
        {
            QWidget host;
            auto* lay = new QVBoxLayout(&host);
            auto* primary = new QPushButton(QString(), &host);
            primary->setObjectName("primary");
            primary->setFixedSize(80, 30);
            lay->addWidget(primary);
            lay->addWidget(new QPushButton("plain", &host));
            lay->addWidget(new QLineEdit(&host));
            lay->addWidget(new QCheckBox("check", &host));
            auto* combo = new QComboBox(&host);
            combo->addItems({"a", "b"});
            lay->addWidget(combo);
            lay->addWidget(new QSlider(Qt::Horizontal, &host));
            lay->addWidget(new QTextEdit(&host));
            host.show();
            QVERIFY(QTest::qWaitForWindowExposed(&host));

            // The rule really applied: an empty #primary button is filled with ACCENT_DIM.
            const QImage img = primary->grab().toImage();
            QCOMPARE(img.pixelColor(img.width() / 2, img.height() / 2).name(), QStringLiteral("#1a4a28"));
        }
        qApp->setStyleSheet(before);
        QVERIFY2(catcher.messages().isEmpty(), qPrintable(catcher.messages().join('\n')));
    }

    // ── fonts ───────────────────────────────────────────────────────────────
    void fonts_roles_follow_settings()
    {
        QTemporaryDir dir;
        sp::Settings s(dir.filePath("settings.json"));
        s.uiFontFamily = "Arial";
        s.uiFontSize = 12;
        s.logFontFamily = "Courier New";
        s.logFontSize = 14;

        sp::ui::Fonts fonts;
        QCOMPARE(fonts.font("ui").pointSize(), 9);   // defaults before apply()
        fonts.apply(s);

        for (const char* role : {"title", "ui", "ui_bold", "ui_sm", "label", "label_sm", "status"}) {
            const QFont f = fonts.font(role);
            QCOMPARE(f.family(), QStringLiteral("Arial"));
            QCOMPARE(f.pointSize(), 12);
            const bool bold = QByteArray(role) == "title" || QByteArray(role) == "ui_bold" || QByteArray(role) == "label";
            QCOMPARE(f.bold(), bold);
        }
        QCOMPARE(fonts.font("log").family(), QStringLiteral("Courier New"));
        QCOMPARE(fonts.font("log").pointSize(), 14);
        QVERIFY(!fonts.font("log").bold());
    }

    void fonts_reapply_to_registered_widgets_skipping_deleted()
    {
        QTemporaryDir dir;
        sp::Settings s(dir.filePath("settings.json"));
        sp::ui::Fonts fonts;

        QLabel title;
        auto* doomed = new QLabel;
        fonts.reg(&title, "title");
        fonts.reg(doomed, "label_sm");
        QCOMPARE(title.font().pointSize(), 9);
        QVERIFY(title.font().bold());
        delete doomed;

        s.uiFontFamily = "Arial";
        s.uiFontSize = 15;
        fonts.apply(s);   // must not touch the deleted label
        QCOMPARE(title.font().family(), QStringLiteral("Arial"));
        QCOMPARE(title.font().pointSize(), 15);
        QVERIFY(title.font().bold());
    }

    void fonts_constructor_leaves_app_font_alone()
    {
        const QFont before = QApplication::font();
        QFont marker(QStringLiteral("Courier New"), 21);
        QApplication::setFont(marker);
        auto restore = qScopeGuard([&] { QApplication::setFont(before); });
        {
            sp::ui::Fonts fonts;   // only apply() may change the application font
            QCOMPARE(QApplication::font().pointSize(), 21);
            QTemporaryDir dir;
            sp::Settings s(dir.filePath("settings.json"));
            s.uiFontFamily = "Arial";
            s.uiFontSize = 13;
            fonts.apply(s);
            QCOMPARE(QApplication::font().pointSize(), 13);
            QCOMPARE(QApplication::font().family(), QStringLiteral("Arial"));
        }
    }

    void fonts_reg_prunes_dead_and_dedups()
    {
        QTemporaryDir dir;
        sp::Settings s(dir.filePath("settings.json"));
        sp::ui::Fonts fonts;

        // Device refreshes rebuild rows: registrations of deleted widgets must not pile up.
        for (int i = 0; i < 50; ++i) {
            auto* row = new QLabel;
            fonts.reg(row, "label_sm");
            delete row;
        }
        QLabel keep;
        fonts.reg(&keep, "label_sm");
        QCOMPARE(fonts.registeredCount(), qsizetype(1));

        // One widget, one role: registering again replaces the old role instead of adding a second.
        fonts.reg(&keep, "title");
        fonts.reg(&keep, "title");
        QCOMPARE(fonts.registeredCount(), qsizetype(1));
        s.uiFontSize = 14;
        fonts.apply(s);
        QVERIFY(keep.font().bold());   // title, not label_sm
        QCOMPARE(keep.font().pointSize(), 14);
    }

    // ── console ─────────────────────────────────────────────────────────────
    void detect_tag_cases_data()
    {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("tag");
        QTest::newRow("cmd") << "$ x" << "cmd";
        QTest::newRow("cmd-indented") << "  $ adb devices" << "cmd";
        QTest::newRow("error") << "ERROR y" << "error";
        QTest::newRow("failed") << "connect failed" << "error";
        QTest::newRow("failure") << "Failure [INSTALL]" << "error";
        QTest::newRow("critical") << "critical stop" << "error";
        QTest::newRow("warn") << "warning" << "warn";
        QTest::newRow("warn-short") << "WARN: slow" << "warn";
        QTest::newRow("exit_ok") << "scrcpy exited (code 0)" << "exit_ok";
        QTest::newRow("exit_err") << "exited (code 1)" << "exit_err";
        QTest::newRow("ping_ok") << QString::fromUtf8("Ping 1.2.3.4 → OK") << "ping_ok";
        QTest::newRow("ping_fail") << QString::fromUtf8("Ping 1.2.3.4 … no response") << "ping_fail";
        QTest::newRow("devinfo-dot") << QString::fromUtf8("  Google · Pixel") << "devinfo";
        QTest::newRow("devinfo-battery") << QString::fromUtf8("  \U0001F50B 80%") << "devinfo";
        QTest::newRow("devinfo-android") << "  Android 14" << "devinfo";
        QTest::newRow("info-found") << QString::fromUtf8("Found: 2 devices …") << "info";
        QTest::newRow("info-selected") << "Selected R58" << "info";
        QTest::newRow("info-connected") << "connected to 10.0.0.2" << "info";
        QTest::newRow("info-saved") << "Log saved" << "info";
        QTest::newRow("info-info") << "INFO: x" << "info";
        QTest::newRow("plain") << "plain" << "";
        QTest::newRow("not-devinfo-unindented") << QString::fromUtf8("Google · Pixel") << "";
    }

    void detect_tag_cases()
    {
        QFETCH(QString, text);
        QFETCH(QString, tag);
        QCOMPARE(sp::ui::ConsoleWidget::detectTag(text), tag);
    }

    void append_from_worker_thread_lands_in_order()
    {
        sp::ui::ConsoleWidget console(nullptr);
        QFuture<void> f = QtConcurrent::run([&console] {
            for (int i = 0; i < 50; ++i)
                console.append(QStringLiteral("line %1").arg(i));
        });
        f.waitForFinished();
        QTRY_COMPARE(nonEmptyLines(console.plainText()).size(), 50);

        const QStringList lines = nonEmptyLines(console.plainText());
        for (int i = 0; i < 50; ++i) {
            QVERIFY2(kTimestamp.match(lines[i]).hasMatch(), qPrintable(lines[i]));
            QCOMPARE(lines[i].mid(11), QStringLiteral("line %1").arg(i));
        }
    }

    void prefix_rendered()
    {
        sp::ui::ConsoleWidget console(nullptr);
        console.append("hello", "R58", QColor("#38bdf8"));
        QTRY_COMPARE(nonEmptyLines(console.plainText()).size(), 1);

        const QString line = nonEmptyLines(console.plainText()).first();
        QVERIFY(kTimestamp.match(line).hasMatch());
        QCOMPARE(line.mid(11), QStringLiteral("[R58] hello"));

        auto* edit = console.findChild<QTextEdit*>();
        QVERIFY(edit);
        const QList<Fragment> frags = fragments(edit);
        QCOMPARE(frags.size(), 3);
        QCOMPARE(frags[0].format.foreground().color(), QColor("#484f58"));   // ts colour
        QCOMPARE(frags[1].text, QStringLiteral("[R58] "));
        QCOMPARE(frags[1].format.foreground().color(), QColor("#38bdf8"));
        QCOMPARE(frags[2].text, QStringLiteral("hello"));
        QCOMPARE(frags[2].format.foreground().style(), Qt::NoBrush);         // follows the default colour
    }

    void tagged_line_is_coloured()
    {
        sp::ui::ConsoleWidget console(nullptr);
        console.append("$ adb devices");
        console.append("ERROR: nope");
        QTRY_COMPARE(nonEmptyLines(console.plainText()).size(), 2);

        const QList<Fragment> frags = fragments(console.findChild<QTextEdit*>());
        QCOMPARE(frags.size(), 4);   // ts, line, ts, line (no prefix)
        QCOMPARE(frags[1].text, QStringLiteral("$ adb devices"));
        QCOMPARE(frags[1].format.foreground().color(), QColor("#2ea043"));
        QCOMPARE(frags[3].format.foreground().color(), QColor("#f78166"));
    }

    void clear_empties_log()
    {
        sp::ui::ConsoleWidget console(nullptr);
        console.append("a");
        QTRY_COMPARE(nonEmptyLines(console.plainText()).size(), 1);
        console.clear();
        QVERIFY(console.plainText().isEmpty());
    }

    void log_is_capped()
    {
        sp::ui::ConsoleWidget console(nullptr);
        auto* edit = console.findChild<QTextEdit*>();
        QVERIFY(edit);
        QCOMPARE(edit->document()->maximumBlockCount(), 20000);   // a chatty session cannot grow it without bound
    }

    void apply_log_style()
    {
        QTemporaryDir dir;
        sp::Settings s(dir.filePath("settings.json"));
        s.logFontFamily = "Courier New";
        s.logFontSize = 13;
        s.logFontColor = "#123456";
        s.wordWrap = false;

        sp::ui::ConsoleWidget console(nullptr);
        auto* edit = console.findChild<QTextEdit*>();
        QVERIFY(edit);
        QCOMPARE(edit->lineWrapMode(), QTextEdit::WidgetWidth);   // Settings default wordWrap = true

        console.applyLogStyle(s);
        QCOMPARE(edit->lineWrapMode(), QTextEdit::NoWrap);
        QCOMPARE(edit->font().family(), QStringLiteral("Courier New"));
        QCOMPARE(edit->font().pointSize(), 13);
        QVERIFY(edit->styleSheet().contains("color: #123456;"));

        s.wordWrap = true;
        console.applyLogStyle(s);
        QCOMPARE(edit->lineWrapMode(), QTextEdit::WidgetWidth);
    }

    // ── program lookup ──────────────────────────────────────────────────────
    // Windows starts a bare "adb" from the current folder before PATH, so the lookup must never
    // answer with one: a program lying in the folder the app was launched from would run.
    void programs_come_from_path_not_the_current_folder()
    {
        namespace paths = sp::ui::paths;
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QDir dir(QFileInfo(root.path()).canonicalFilePath());
        QVERIFY(dir.mkpath("onpath") && dir.mkpath("cwd"));
        const auto makeExe = [&dir](const QString& relative) {
            QFile f(dir.filePath(relative));
            return f.open(QIODevice::WriteOnly) && f.write("x") == 1
                   && f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        };
        const QString adb = paths::exeName("adb"), scrcpy = paths::exeName("scrcpy");
        QVERIFY(makeExe("cwd/" + adb) && makeExe("cwd/" + scrcpy));

        const QByteArray savedPath = qgetenv("PATH");
        const QString savedCwd = QDir::currentPath();
        sp::Settings::setLegacyPathForTests(QString());
        const auto restore = qScopeGuard([&] {
            qputenv("PATH", savedPath);
            QDir::setCurrent(savedCwd);
        });
        qputenv("PATH", QDir::toNativeSeparators(dir.filePath("onpath")).toLocal8Bit());
        QVERIFY(QDir::setCurrent(dir.filePath("cwd")));

#ifdef Q_OS_WIN   // elsewhere a bare name is looked up on PATH only
        for (const QString& program : {paths::scrcpyProgram({}), paths::adbProgram({}, paths::scrcpyProgram({}))}) {
            QVERIFY2(QFileInfo(program).isAbsolute() && !QFileInfo::exists(program), qPrintable(program));
            QVERIFY(paths::describeProgram(program).endsWith(QStringLiteral(" (missing)")));
        }
#endif
        QVERIFY(makeExe("onpath/" + adb) && makeExe("onpath/" + scrcpy));
        QCOMPARE(paths::scrcpyProgram({}), dir.filePath("onpath/" + scrcpy));
        QCOMPARE(paths::adbProgram({}, paths::scrcpyProgram({})), dir.filePath("onpath/" + adb));
        QCOMPARE(paths::scrcpyProgram(QStringLiteral(" scrcpy ")), dir.filePath("onpath/" + scrcpy));
        QCOMPARE(paths::adbProgram(QStringLiteral("C:/tools/adb.exe"), {}), QStringLiteral("C:/tools/adb.exe"));
    }

    // ── toast ───────────────────────────────────────────────────────────────
    void toasts_stack_bottom_right_and_dismiss()
    {
        WarningCatcher catcher;
        sp::ui::Toast::show("one", "first", 300);
        sp::ui::Toast::show("two", "second", 600);

        QList<sp::ui::Toast*> toasts = visibleToasts();
        QCOMPARE(toasts.size(), 2);
        std::sort(toasts.begin(), toasts.end(), [](auto* a, auto* b) { return a->y() > b->y(); });

        const QRect geo = QGuiApplication::primaryScreen()->availableGeometry();
        for (int i = 0; i < 2; ++i) {
            QCOMPARE(toasts[i]->size(), QSize(320, 84));
            QCOMPARE(toasts[i]->x(), geo.right() - 320 - 16);
            QCOMPARE(toasts[i]->y(), geo.bottom() - (84 + 8) * (i + 1) - 16);
        }
        QPointer<sp::ui::Toast> second = toasts[1];
        QVERIFY(toasts[0]->findChildren<QLabel*>().size() == 2);
        for (const QLabel* l : toasts[0]->findChildren<QLabel*>())   // device/server strings are never rich text
            QCOMPARE(l->textFormat(), Qt::PlainText);

        // The first expires; the survivor drops into slot 0.
        QTRY_COMPARE(visibleToasts().size(), 1);
        QVERIFY(second);
        QCOMPARE(second->y(), geo.bottom() - (84 + 8) - 16);

        QTRY_VERIFY(second.isNull());   // closed and deleted
        QVERIFY2(catcher.messages().isEmpty(), qPrintable(catcher.messages().join('\n')));
    }

    void toast_deleted_early_leaves_the_stack()
    {
        // A toast destroyed by someone else (e.g. qDeleteAll of top-level widgets) must not stay in
        // the stack as a dangling pointer: the next toast takes slot 0.
        sp::ui::Toast::show("gone", "deleted early", 60000);
        QList<sp::ui::Toast*> toasts = visibleToasts();
        QCOMPARE(toasts.size(), 1);
        delete toasts.first();
        sp::ui::Toast::show("next", "takes slot 0", 300);
        toasts = visibleToasts();
        QCOMPARE(toasts.size(), 1);
        const QRect geo = QGuiApplication::primaryScreen()->availableGeometry();
        QCOMPARE(toasts.first()->y(), geo.bottom() - (84 + 8) - 16);
        QPointer<sp::ui::Toast> next = toasts.first();
        QTRY_VERIFY(next.isNull());
    }

    // ── tray ────────────────────────────────────────────────────────────────
    void tray_unavailable_minimize_is_noop()
    {
        QMainWindow win;
        sp::ui::TrayController tray(&win);
        QCOMPARE(tray.available(), QSystemTrayIcon::isSystemTrayAvailable());
        if (tray.available())
            QSKIP("a system tray is available here; covered by tray_minimize_hides_window");

        win.show();
        QVERIFY(QTest::qWaitForWindowExposed(&win));
        tray.minimizeToTray();
        QVERIFY(win.isVisible());
        win.showMinimized();
        QTest::qWait(50);
        QVERIFY(win.isVisible());   // no tray: minimising stays a plain minimise
        QVERIFY(visibleToasts().isEmpty());
    }

    // Found by review: the tray's Show (and a re-dock) used showNormal(), which un-maximised the
    // window and dropped full screen.
    void show_restored_keeps_maximized_and_full_screen()
    {
        QMainWindow win;
        win.showMaximized();
        QVERIFY(QTest::qWaitForWindowExposed(&win));
        // On X11 the window manager applies the state, later; xvfb without one never maximises.
        if (!QTest::qWaitFor([&] { return win.isMaximized(); }, 2000))
            QSKIP("this platform's window manager does not maximise windows");
        win.setWindowState(win.windowState() | Qt::WindowMinimized);   // minimised, then hidden in the tray
        win.hide();
        sp::ui::showRestored(&win);
        QVERIFY(win.isVisible());
        QTRY_VERIFY(!win.isMinimized());
        QTRY_VERIFY(win.isMaximized());

        win.showFullScreen();
        QTRY_VERIFY(win.isFullScreen());
        win.setWindowState(win.windowState() | Qt::WindowMinimized);
        win.hide();
        sp::ui::showRestored(&win);
        QVERIFY(win.isVisible());
        QTRY_VERIFY(!win.isMinimized());
        QTRY_VERIFY(win.isFullScreen());
    }

    void tray_minimize_hides_window()
    {
        if (!QSystemTrayIcon::isSystemTrayAvailable())
            QSKIP("no system tray on this platform (offscreen)");

        QMainWindow win;
        sp::ui::TrayController tray(&win);
        QVERIFY(tray.available());
        win.show();
        QVERIFY(QTest::qWaitForWindowExposed(&win));
        tray.minimizeToTray();
        QVERIFY(!win.isVisible());
        QCOMPARE(visibleToasts().size(), 1);

        // Minimising the window goes to the tray by itself...
        win.showNormal();
        QVERIFY(QTest::qWaitForWindowExposed(&win));
        win.showMinimized();
        QTRY_VERIFY(!win.isVisible());

        // ...unless turned off (Settings::minimizeToTray).
        tray.setAutoMinimize(false);
        win.showNormal();
        QVERIFY(QTest::qWaitForWindowExposed(&win));
        win.showMinimized();
        QTest::qWait(100);
        QVERIFY(win.isVisible());
    }
};

QTEST_MAIN(ConsoleTest)
#include "console_test.moc"
