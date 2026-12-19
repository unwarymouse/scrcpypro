#include "sp/Settings.h"

#include "JsonFile.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

#include <cmath>
#include <limits>
#include <optional>
#include <utility>

namespace sp {

namespace {

constexpr int kFormatVersion = 1;
constexpr auto kLegacyFileName = "scrcpy_gui_settings.json";

std::optional<QString>& legacyOverride()
{
    static std::optional<QString> path;
    return path;
}

// The value under the camelCase key, else under the legacy snake_case key; camelCase wins only
// when it holds a usable value (see the typed readers below).
template <typename T, typename Reader>
void readInto(const QJsonObject& o, const char* camel, const char* snake, T& field, Reader read)
{
    for (const char* key : {camel, snake}) {
        if (std::optional<T> v = read(o.value(QLatin1String(key)))) {
            field = std::move(*v);
            return;
        }
    }
}

std::optional<QString> asString(const QJsonValue& v)
{
    return v.isString() ? std::optional<QString>(v.toString()) : std::nullopt;
}

std::optional<bool> asBool(const QJsonValue& v)
{
    return v.isBool() ? std::optional<bool>(v.toBool()) : std::nullopt;
}

std::optional<int> asPositiveInt(const QJsonValue& v)
{
    if (!v.isDouble())
        return std::nullopt;
    const double d = v.toDouble();
    if (d != std::floor(d) || d < 1 || d > std::numeric_limits<int>::max())
        return std::nullopt;
    return int(d);
}

std::optional<QByteArray> asBase64(const QJsonValue& v)
{
    if (!v.isString())
        return std::nullopt;
    auto decoded = QByteArray::fromBase64Encoding(v.toString().toLatin1(),
                                                  QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded)
        return std::nullopt;
    return std::move(decoded.decoded);
}

QString base64(const QByteArray& bytes)
{
    return QString::fromLatin1(bytes.toBase64());
}

} // namespace

Settings::Settings(QString filePath, QObject* parent)
    : QObject(parent), m_path(std::move(filePath))
{
}

QString Settings::defaultDir()
{
    // Equals AppConfigLocation for an app named "scrcpy_pro" without an organization, but does
    // not depend on the QCoreApplication names being set yet.
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation))
        .filePath(QStringLiteral("scrcpy_pro"));
}

QString Settings::legacySettingsPath()
{
    if (legacyOverride())
        return *legacyOverride();
    if (QCoreApplication::instance()) {
        const QString besideExe =
            QDir(QCoreApplication::applicationDirPath()).filePath(QString::fromLatin1(kLegacyFileName));
        if (QFileInfo::exists(besideExe))
            return besideExe;
    }
    return {};
}

void Settings::setLegacyPathForTests(const QString& path)
{
    legacyOverride() = path;
}

bool Settings::load()
{
    QJsonObject root;
    switch (jsonfile::readObject(m_path, root)) {
    case jsonfile::ReadStatus::Missing:
        return true;
    case jsonfile::ReadStatus::Malformed:
        return false;
    case jsonfile::ReadStatus::Ok:
        break;
    }
    applyJson(root);
    return true;
}

bool Settings::save() const
{
    return jsonfile::writeObjectAtomic(m_path, toJson());
}

QJsonObject Settings::toJson() const
{
    return {
        {"version", kFormatVersion},
        {"defaultOptions", defaultOptions.toJson()},
        {"uiFontFamily", uiFontFamily},
        {"uiFontSize", uiFontSize},
        {"uiFontColor", uiFontColor},
        {"logFontFamily", logFontFamily},
        {"logFontSize", logFontSize},
        {"logFontColor", logFontColor},
        {"wordWrap", wordWrap},
        {"forceWirelessAdb", forceWirelessAdb},
        {"restartAdbOnLaunch", restartAdbOnLaunch},
        {"minimizeToTray", minimizeToTray},
        {"adbPathOverride", adbPathOverride},
        {"scrcpyPathOverride", scrcpyPathOverride},
        {"screenshotDir", screenshotDir},
        {"recordDir", recordDir},
        {"showStats", showStats},
        {"dualPane", dualPane},
        {"dualLeftId", dualLeftId},
        {"dualRightId", dualRightId},
        {"windowGeometry", base64(windowGeometry)},
        {"splitterState", base64(splitterState)},
    };
}

void Settings::applyJson(const QJsonObject& o)
{
    const QJsonValue options = o.value("defaultOptions");
    if (options.isObject())
        defaultOptions = SessionOptions::fromJson(options.toObject(), defaultOptions);

    readInto(o, "uiFontFamily", "ui_font_family", uiFontFamily, asString);
    readInto(o, "uiFontSize", "ui_font_size", uiFontSize, asPositiveInt);
    readInto(o, "uiFontColor", "ui_font_color", uiFontColor, asString);
    readInto(o, "logFontFamily", "log_font_family", logFontFamily, asString);
    readInto(o, "logFontSize", "log_font_size", logFontSize, asPositiveInt);
    readInto(o, "logFontColor", "log_font_color", logFontColor, asString);
    readInto(o, "wordWrap", "word_wrap", wordWrap, asBool);
    readInto(o, "forceWirelessAdb", "force_wireless_adb", forceWirelessAdb, asBool);
    readInto(o, "restartAdbOnLaunch", "restart_adb_on_launch", restartAdbOnLaunch, asBool);
    readInto(o, "minimizeToTray", "minimize_to_tray", minimizeToTray, asBool);
    readInto(o, "adbPathOverride", "adb_path_override", adbPathOverride, asString);
    readInto(o, "scrcpyPathOverride", "scrcpy_path_override", scrcpyPathOverride, asString);
    readInto(o, "screenshotDir", "screenshot_dir", screenshotDir, asString);
    readInto(o, "recordDir", "record_dir", recordDir, asString);
    if (const std::optional<bool> v = asBool(o.value(QLatin1String("showStats"))))   // no legacy key
        showStats = *v;
    if (const std::optional<bool> v = asBool(o.value(QLatin1String("dualPane"))))
        dualPane = *v;
    if (const std::optional<QString> v = asString(o.value(QLatin1String("dualLeftId"))))
        dualLeftId = *v;
    if (const std::optional<QString> v = asString(o.value(QLatin1String("dualRightId"))))
        dualRightId = *v;
    readInto(o, "windowGeometry", "window_geometry", windowGeometry, asBase64);
    readInto(o, "splitterState", "splitter_state", splitterState, asBase64);
    emit changed();
}

} // namespace sp
