#include "sp/Version.h"

#include <QApplication>
#include <QMainWindow>

#include <cstdio>
#include <cstring>

int main(int argc, char* argv[])
{
    // Build check for scripts: no window, no platform plugin, just the version.
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--self-test") == 0) {
            std::printf("%s\n", sp::kAppVersion);
            return 0;
        }
    }

    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("scrcpy pro"));
    QApplication::setOrganizationName(QStringLiteral("scrcpy_pro"));

    QMainWindow window;   // replaced by sp::ui::MainWindow in T15
    window.setWindowTitle(QStringLiteral("scrcpy pro"));
    window.show();

    return app.exec();
}
