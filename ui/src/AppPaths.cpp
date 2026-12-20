#include "sp/ui/AppPaths.h"

#include "sp/Settings.h"
#include "sp/Version.h"
#include "sp/adb/AdbClient.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>

namespace sp::ui::paths {

namespace {

// A bare program name as the full path PATH gives it. Windows starts a bare name from the exe's and
// the current folder before it looks at PATH, so an adb.exe or scrcpy.exe lying in the folder the app
// was launched from would run instead of the one describeProgram() reports.
QString throughPath(const QString& program)
{
    if (program.contains(QLatin1Char('/')) || program.contains(QLatin1Char('\\')))
        return program;
    const QString found = QStandardPaths::findExecutable(QFileInfo(program).suffix().isEmpty() ? exeName(program) : program);
    return found.isEmpty() ? program : found;
}

// What to start when nothing was found: on Windows the place beside the exe where it would belong
// (a bare name would still run one from the current folder), elsewhere the bare name (PATH only).
QString missingProgram(const QString& base)
{
#ifdef Q_OS_WIN
    return QDir(QCoreApplication::applicationDirPath()).filePath(exeName(base));
#else
    return base;
#endif
}

} // namespace

QString native(const QString& path)
{
    return QDir::toNativeSeparators(path);
}

QString exeName(const QString& base)
{
#ifdef Q_OS_WIN
    return base + QStringLiteral(".exe");
#else
    return base;
#endif
}

QString describeProgram(const QString& program)
{
    const QFileInfo fi(program);
    if (fi.isAbsolute() || program.contains(QLatin1Char('/')) || program.contains(QLatin1Char('\\')))
        return fi.exists() ? native(program) : native(program) + QStringLiteral(" (missing)");
    const QString resolved = QStandardPaths::findExecutable(program);
    return resolved.isEmpty() ? program + QStringLiteral(" (not found on PATH)")
                              : QStringLiteral("%1 (%2)").arg(program, native(resolved));
}

QString existingIn(const QString& dir, const QString& file)
{
    if (dir.isEmpty())
        return {};
    const QString path = QDir(dir).filePath(file);
    return QFileInfo(path).isFile() ? QDir::cleanPath(path) : QString();
}

QString legacyDir()
{
    const QString legacy = Settings::legacySettingsPath();
    return legacy.isEmpty() ? QString() : QFileInfo(legacy).absolutePath();
}

QString bundledServerPath()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString versioned = QStringLiteral("scrcpy-server-v%1").arg(QLatin1String(kServerVersion));
    for (const QString& dir : {QDir(appDir).filePath(QStringLiteral("scrcpy-server")), appDir}) {
        for (const QString& name : {QStringLiteral("scrcpy-server"), versioned}) {
            const QString path = existingIn(dir, name);
            if (!path.isEmpty())
                return path;
        }
    }
    return {};
}

QString scrcpyProgram(const QString& override)
{
    if (!override.trimmed().isEmpty())
        return throughPath(override.trimmed());
    for (const QString& dir : {QCoreApplication::applicationDirPath(), legacyDir()}) {
        const QString found = existingIn(dir, exeName(QStringLiteral("scrcpy")));
        if (!found.isEmpty())
            return found;
    }
    const QString onPath = throughPath(QStringLiteral("scrcpy"));
    return onPath == QLatin1String("scrcpy") ? missingProgram(onPath) : onPath;
}

QString adbProgram(const QString& override, const QString& scrcpyProgram)
{
    if (!override.trimmed().isEmpty())
        return throughPath(override.trimmed());
    const QString program = throughPath(AdbClient::locateBundledAdb());
    // Not bundled and not on PATH: the Python launcher's rule, adb next to scrcpy (or in the
    // legacy launcher's folder).
    if (program == QLatin1String("adb")) {
        const QFileInfo scrcpy(scrcpyProgram);
        const QString scrcpyDir = scrcpy.isAbsolute() ? scrcpy.absolutePath() : QString();
        for (const QString& dir : {scrcpyDir, legacyDir()}) {
            const QString found = existingIn(dir, exeName(QStringLiteral("adb")));
            if (!found.isEmpty())
                return found;
        }
        return missingProgram(program);
    }
    return program;
}

QString absoluteProgram(const QString& program)
{
    const QFileInfo fi(program);
    if (fi.isAbsolute())
        return fi.isFile() ? native(fi.absoluteFilePath()) : QString();
    return native(QStandardPaths::findExecutable(program));
}

QString moveAside(const QString& path)
{
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    QString backup = QStringLiteral("%1.bad-%2").arg(path, stamp);
    for (int n = 2; QFileInfo::exists(backup) && n < 100; ++n)
        backup = QStringLiteral("%1.bad-%2-%3").arg(path, stamp).arg(n);
    return QFile::rename(path, backup) ? backup : QString();
}

} // namespace sp::ui::paths
