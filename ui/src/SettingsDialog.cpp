#include "sp/ui/SettingsDialog.h"

#include "sp/ui/Fonts.h"
#include "sp/ui/Theme.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QFileDialog>
#include <QFontComboBox>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QVBoxLayout>

namespace sp::ui {

namespace {

const char* const kUiPreview = "The quick brown fox  •  192.168.1.1:5555  •  AaBbCc 0123";
const char* const kLogPreview = "[12:34:56] $ scrcpy --serial 192.168.1.42:5555 --no-audio";

// The Settings keys this dialog edits; OK copies exactly these into the live settings.
const char* const kDialogKeys[] = {
    "uiFontFamily",       "uiFontSize",      "uiFontColor",        "logFontFamily", "logFontSize",
    "logFontColor",       "wordWrap",        "adbPathOverride",    "scrcpyPathOverride",
    "screenshotDir",      "recordDir",       "restartAdbOnLaunch", "minimizeToTray",
};

QJsonObject dialogFields(const Settings& s)
{
    const QJsonObject all = s.toJson();
    QJsonObject out;
    for (const char* key : kDialogKeys)
        out.insert(QLatin1String(key), all.value(QLatin1String(key)));
    return out;
}

// The dialog's own chrome uses fixed fonts (like the Python dialog) so it does not reflow while
// the UI font is previewed.
QFont fixedFont(int size, bool bold = false)
{
    QFont f(QStringLiteral("Consolas"), size);
    f.setBold(bold);
    return f;
}

QString colorQss(const QString& color)
{
    return QStringLiteral("color: %1; background: transparent;").arg(color);
}

QLabel* heading(const QString& text, QWidget* parent)
{
    auto* l = new QLabel(text, parent);
    l->setStyleSheet(colorQss(QString::fromLatin1(theme::kAccent)));
    l->setFont(fixedFont(10, true));
    return l;
}

QFrame* divider(QWidget* parent)
{
    auto* d = new QFrame(parent);
    d->setObjectName(QStringLiteral("divider"));
    d->setFixedHeight(1);
    return d;
}

// _row: a fixed-width secondary-colour label followed by the caller's widgets.
QHBoxLayout* labelledRow(QVBoxLayout* col, const QString& text, int labelWidth)
{
    auto* row = new QWidget(col->parentWidget());
    auto* h = new QHBoxLayout(row);
    h->setContentsMargins(0, 2, 0, 2);
    auto* lbl = new QLabel(text, row);
    lbl->setFixedWidth(labelWidth);
    lbl->setStyleSheet(colorQss(QString::fromLatin1(theme::kTextSec)));
    lbl->setFont(fixedFont(11));
    h->addWidget(lbl);
    col->addWidget(row);
    return h;
}

void styleSwatch(QPushButton* swatch, const QString& color)
{
    swatch->setText(color);
    swatch->setStyleSheet(QStringLiteral("background: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 5px;")
                              .arg(color, theme::contrastColor(color), QLatin1String(theme::kBorder)));
}

} // namespace

SettingsDialog::SettingsDialog(Settings* live, Fonts* fonts, QWidget* parent)
    : QDialog(parent)
    , m_live(live)
    , m_fonts(fonts)
{
    m_original.applyJson(live->toJson());
    m_candidate.applyJson(live->toJson());
    m_appliedFontKey = fontKey(m_original);   // the fonts already show the live settings

    setWindowTitle(QStringLiteral("Settings"));
    setModal(true);
    setFont(fixedFont(11));
    resize(640, 600);
    setMinimumSize(560, 480);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    root->addWidget(buildHeader());

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* body = new QWidget;
    scroll->setWidget(body);
    root->addWidget(scroll, 1);

    auto* col = new QVBoxLayout(body);
    col->setContentsMargins(20, 12, 20, 12);
    col->setSpacing(2);
    buildFontSection(col, QStringLiteral("UI FONT  —  headers, buttons, sidebar, labels"), true,
                     QString::fromUtf8(kUiPreview));
    col->addWidget(divider(body));
    buildFontSection(col, QStringLiteral("OUTPUT FONT  —  log / terminal view"), false, QString::fromUtf8(kLogPreview));
    col->addWidget(divider(body));
    buildDisplaySection(col);
    col->addWidget(divider(body));
    buildPathsSection(col);
    col->addStretch(1);
}

QWidget* SettingsDialog::buildHeader()
{
    auto* hdr = new QFrame(this);
    hdr->setObjectName(QStringLiteral("header"));
    hdr->setFixedHeight(46);
    auto* h = new QHBoxLayout(hdr);
    h->setContentsMargins(12, 0, 12, 0);

    auto* title = new QLabel(QStringLiteral("⚙  Settings"), hdr);
    title->setFont(fixedFont(13, true));
    h->addWidget(title);

    auto* reset = new QPushButton(QStringLiteral("↺  Reset to Defaults"), hdr);
    reset->setObjectName(QStringLiteral("ghost"));
    reset->setAutoDefault(false);
    connect(reset, &QPushButton::clicked, this, &SettingsDialog::resetToDefaults);
    h->addSpacing(12);
    h->addWidget(reset);
    h->addStretch(1);

    auto* cancel = new QPushButton(QStringLiteral("Cancel"), hdr);
    cancel->setObjectName(QStringLiteral("cancelButton"));
    cancel->setAutoDefault(false);
    connect(cancel, &QPushButton::clicked, this, &SettingsDialog::reject);
    h->addWidget(cancel);

    auto* ok = new QPushButton(QStringLiteral("OK"), hdr);
    ok->setObjectName(QStringLiteral("primary"));
    ok->setFont(fixedFont(11, true));
    ok->setDefault(true);
    connect(ok, &QPushButton::clicked, this, &SettingsDialog::accept);
    h->addWidget(ok);
    return hdr;
}

void SettingsDialog::buildFontSection(QVBoxLayout* col, const QString& title, bool ui, const QString& previewText)
{
    QWidget* body = col->parentWidget();
    col->addSpacing(8);
    col->addWidget(heading(title, body));

    FontSection& sec = ui ? m_ui : m_log;
    const QString prefix = ui ? QStringLiteral("uiFont") : QStringLiteral("logFont");
    QString& family = ui ? m_candidate.uiFontFamily : m_candidate.logFontFamily;
    int& size = ui ? m_candidate.uiFontSize : m_candidate.logFontSize;
    const QString& color = ui ? m_candidate.uiFontColor : m_candidate.logFontColor;

    sec.family = new QFontComboBox(body);
    sec.family->setObjectName(prefix + QStringLiteral("Family"));
    sec.family->setAccessibleName(ui ? QStringLiteral("UI font family") : QStringLiteral("Output font family"));
    sec.family->setCurrentFont(QFont(family));
    connect(sec.family, &QFontComboBox::currentFontChanged, this, [this, &family](const QFont& f) {
        family = f.family();
        refreshPreviews();
        preview();
    });
    labelledRow(col, QStringLiteral("Family"), 60)->addWidget(sec.family, 1);

    sec.size = new QSlider(Qt::Horizontal, body);
    sec.size->setObjectName(prefix + QStringLiteral("Size"));
    sec.size->setAccessibleName(ui ? QStringLiteral("UI font size") : QStringLiteral("Output font size"));
    sec.size->setRange(8, 24);
    sec.size->setValue(size);
    sec.sizeValue = new QLabel(QString::number(size), body);
    sec.sizeValue->setObjectName(prefix + QStringLiteral("SizeValue"));
    sec.sizeValue->setFont(fixedFont(11, true));
    sec.sizeValue->setFixedWidth(28);
    sec.sizeValue->setAlignment(Qt::AlignCenter);
    connect(sec.size, &QSlider::valueChanged, this, [this, &size, &sec](int value) {
        size = value;
        sec.sizeValue->setText(QString::number(value));
        refreshPreviews();
        preview();
    });
    QHBoxLayout* sizeRow = labelledRow(col, QStringLiteral("Size"), 60);
    sizeRow->addWidget(sec.size, 1);
    sizeRow->addWidget(sec.sizeValue);

    sec.swatch = new QPushButton(body);
    sec.swatch->setObjectName(prefix + QStringLiteral("Color"));
    sec.swatch->setAccessibleName(ui ? QStringLiteral("UI font colour") : QStringLiteral("Output font colour"));
    sec.swatch->setAutoDefault(false);
    styleSwatch(sec.swatch, color);
    connect(sec.swatch, &QPushButton::clicked, this, [this, ui] { pickColor(ui); });
    labelledRow(col, QStringLiteral("Color"), 60)->addWidget(sec.swatch, 1);

    sec.preview = new QLabel(previewText, body);
    sec.preview->setObjectName(prefix + QStringLiteral("Preview"));
    col->addSpacing(6);
    col->addWidget(sec.preview);
    refreshPreviews();
}

void SettingsDialog::buildDisplaySection(QVBoxLayout* col)
{
    col->addSpacing(8);
    col->addWidget(heading(QStringLiteral("DISPLAY"), col->parentWidget()));
    m_wordWrap = new QCheckBox(QStringLiteral("Word wrap in output log"), col->parentWidget());
    m_wordWrap->setObjectName(QStringLiteral("wordWrap"));
    m_wordWrap->setChecked(m_candidate.wordWrap);
    m_wordWrap->setFont(fixedFont(12));
    connect(m_wordWrap, &QCheckBox::toggled, this, [this](bool on) {
        m_candidate.wordWrap = on;
        preview();
    });
    col->addWidget(m_wordWrap);
}

void SettingsDialog::buildPathsSection(QVBoxLayout* col)
{
    col->addSpacing(8);
    col->addWidget(heading(QStringLiteral("PATHS & BEHAVIOR"), col->parentWidget()));
    m_adbPath = addPathRow(col, QStringLiteral("adb"), QStringLiteral("adbPathOverride"), &Settings::adbPathOverride,
                           QStringLiteral("auto (bundled / PATH)"), false);
    m_scrcpyPath = addPathRow(col, QStringLiteral("scrcpy"), QStringLiteral("scrcpyPathOverride"),
                              &Settings::scrcpyPathOverride, QStringLiteral("auto (bundled / PATH)"), false);
    m_screenshotDir = addPathRow(col, QStringLiteral("Screenshots"), QStringLiteral("screenshotDir"),
                                 &Settings::screenshotDir, QStringLiteral("not set"), true);
    m_recordDir = addPathRow(col, QStringLiteral("Recordings"), QStringLiteral("recordDir"), &Settings::recordDir,
                             QStringLiteral("not set"), true);

    auto addCheck = [&](const QString& text, const QString& name, bool Settings::*field) {
        auto* cb = new QCheckBox(text, col->parentWidget());
        cb->setObjectName(name);
        cb->setChecked(m_candidate.*field);
        cb->setFont(fixedFont(12));
        connect(cb, &QCheckBox::toggled, this, [this, field](bool on) {
            m_candidate.*field = on;
            preview();
        });
        col->addWidget(cb);
        return cb;
    };
    col->addSpacing(4);
    m_restartAdb = addCheck(QStringLiteral("Restart the adb server on launch"), QStringLiteral("restartAdbOnLaunch"),
                            &Settings::restartAdbOnLaunch);
    m_minimizeToTray = addCheck(QStringLiteral("Minimize to tray"), QStringLiteral("minimizeToTray"),
                                &Settings::minimizeToTray);
}

QLineEdit* SettingsDialog::addPathRow(QVBoxLayout* col, const QString& label, const QString& objectName,
                                      QString Settings::*field, const QString& placeholder, bool directory)
{
    QHBoxLayout* h = labelledRow(col, label, 96);
    auto* edit = new QLineEdit(m_candidate.*field, col->parentWidget());
    edit->setObjectName(objectName);
    edit->setAccessibleName(label);
    edit->setPlaceholderText(placeholder);
    edit->setClearButtonEnabled(true);
    connect(edit, &QLineEdit::textChanged, this, [this, field](const QString& text) {
        m_candidate.*field = text.trimmed();
        preview();
    });
    auto* browse = new QPushButton(QStringLiteral("Browse…"), col->parentWidget());
    browse->setAutoDefault(false);
    connect(browse, &QPushButton::clicked, this, [this, edit, label, directory] {
        const QString current = edit->text().trimmed();
        const QString chosen = directory
            ? QFileDialog::getExistingDirectory(this, QStringLiteral("Choose the %1 folder").arg(label.toLower()), current)
            : QFileDialog::getOpenFileName(this, QStringLiteral("Choose the %1 executable").arg(label), current);
        if (!chosen.isEmpty())
            edit->setText(chosen);
    });
    h->addWidget(edit, 1);
    h->addWidget(browse);
    return edit;
}

void SettingsDialog::pickColor(bool ui)
{
    QString& color = ui ? m_candidate.uiFontColor : m_candidate.logFontColor;
    const QColor chosen = QColorDialog::getColor(QColor(color), this,
                                                 ui ? QStringLiteral("Choose UI font color")
                                                    : QStringLiteral("Choose Output font color"));
    if (!chosen.isValid())
        return;
    color = chosen.name().toUpper();
    styleSwatch((ui ? m_ui : m_log).swatch, color);
    refreshPreviews();
    preview();
}

void SettingsDialog::resetToDefaults()
{
    const Settings defaults{QString()};
    m_candidate.applyJson(dialogFields(defaults));
    syncWidgets();
    refreshPreviews();
    preview();
}

void SettingsDialog::syncWidgets()
{
    const auto syncFont = [](FontSection& sec, const QString& family, int size, const QString& color) {
        const QSignalBlocker b1(sec.family), b2(sec.size);
        sec.family->setCurrentFont(QFont(family));
        sec.size->setValue(size);
        sec.sizeValue->setText(QString::number(size));
        styleSwatch(sec.swatch, color);
    };
    syncFont(m_ui, m_candidate.uiFontFamily, m_candidate.uiFontSize, m_candidate.uiFontColor);
    syncFont(m_log, m_candidate.logFontFamily, m_candidate.logFontSize, m_candidate.logFontColor);

    const QSignalBlocker b1(m_wordWrap), b2(m_adbPath), b3(m_scrcpyPath), b4(m_screenshotDir), b5(m_recordDir),
        b6(m_restartAdb), b7(m_minimizeToTray);
    m_wordWrap->setChecked(m_candidate.wordWrap);
    m_adbPath->setText(m_candidate.adbPathOverride);
    m_scrcpyPath->setText(m_candidate.scrcpyPathOverride);
    m_screenshotDir->setText(m_candidate.screenshotDir);
    m_recordDir->setText(m_candidate.recordDir);
    m_restartAdb->setChecked(m_candidate.restartAdbOnLaunch);
    m_minimizeToTray->setChecked(m_candidate.minimizeToTray);
}

void SettingsDialog::refreshPreviews()
{
    const auto refresh = [](QLabel* preview, const QString& family, int size, const QString& color) {
        if (!preview)
            return;
        preview->setFont(QFont(family, size));
        preview->setStyleSheet(colorQss(color));
    };
    refresh(m_ui.preview, m_candidate.uiFontFamily, m_candidate.uiFontSize, m_candidate.uiFontColor);
    refresh(m_log.preview, m_candidate.logFontFamily, m_candidate.logFontSize, m_candidate.logFontColor);
}

void SettingsDialog::preview()
{
    previewSettings(m_candidate);
}

void SettingsDialog::previewSettings(const Settings& s)
{
    // Re-applying every registered widget's font is costly; do it only when a font field changed
    // (not on every keystroke in a path field).
    const QString key = fontKey(s);
    if (m_fonts && key != m_appliedFontKey) {
        m_fonts->apply(s);
        m_appliedFontKey = key;
    }
    emit previewChanged(s);
}

QString SettingsDialog::fontKey(const Settings& s)
{
    return QStringLiteral("%1/%2/%3/%4").arg(s.uiFontFamily).arg(s.uiFontSize).arg(s.logFontFamily).arg(s.logFontSize);
}

void SettingsDialog::accept()
{
    // Only the dialog's own fields: whatever else the app wrote to `live` meanwhile stays.
    m_live->applyJson(dialogFields(m_candidate));   // emits changed()
    if (!m_live->save())
        qWarning("SettingsDialog: could not save %s", qPrintable(m_live->filePath()));
    QDialog::accept();
}

void SettingsDialog::reject()
{
    previewSettings(m_original);
    QDialog::reject();
}

} // namespace sp::ui
