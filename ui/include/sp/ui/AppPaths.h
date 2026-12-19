#pragma once

#include <QString>

// Where the application finds its programs and files (AppController's path rules).
namespace sp::ui::paths {

QString native(const QString& path);     // QDir::toNativeSeparators
QString exeName(const QString& base);    // "adb" -> "adb.exe" on Windows

// "adb (C:\...\adb.exe)" for a bare program name resolved through PATH, the native path otherwise
// ("… (missing)" / "… (not found on PATH)" when it is not there).
QString describeProgram(const QString& program);

// <dir>/<file> when it is a file ("" otherwise; a same-named folder is no match).
QString existingIn(const QString& dir, const QString& file);

// The folder of the retired Python launcher's settings (beside the exe), "" if there is none.
QString legacyDir();

// The scrcpy-server jar of the bundle: <appDir>/scrcpy-server/ (cmake/BundleTools.cmake), else the
// app folder itself (the older layout). "" = not bundled.
QString bundledServerPath();

// The scrcpy binary of external windows: the override, else next to the exe (the bundle), else in
// the legacy launcher's folder, else the one on PATH. Always a full path on Windows, also when there
// is none (then one that does not exist): a bare name would run a scrcpy.exe of the current folder.
QString scrcpyProgram(const QString& override);

// The adb program: the override, else AdbClient::locateBundledAdb(); when that is a bare "adb" that
// PATH does not have: adb next to `scrcpyProgram` or in the legacy launcher's folder. A full path on
// Windows, like scrcpyProgram().
QString adbProgram(const QString& override, const QString& scrcpyProgram);

// The native absolute path of a program (resolved through PATH for a bare name); "" if unresolvable.
QString absoluteProgram(const QString& program);

// Moves an unreadable config file to "<name>.bad-<yyyyMMdd-HHmmss>" so no later save overwrites it.
// Returns the backup's path, "" when the rename failed.
QString moveAside(const QString& path);

} // namespace sp::ui::paths
