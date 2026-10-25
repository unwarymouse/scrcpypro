#include "sp/Settings.h"
#include "sp/Version.h"
#include "sp/ui/AppController.h"
#include "sp/ui/Theme.h"

#include <QApplication>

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
    QApplication::setWindowIcon(sp::ui::theme::appIcon());
    // Closing the window starts AppController::shutdown(), which lets running scrcpy windows close
    // gracefully (finalising recordings) before it reports shutdownFinished; the tray also hides
    // the window. So the last window closing must not end the event loop by itself.
    QApplication::setQuitOnLastWindowClosed(false);
    app.setStyleSheet(sp::ui::theme::stylesheet());

    sp::ui::AppController controller(sp::Settings::defaultDir());
    QObject::connect(&controller, &sp::ui::AppController::shutdownFinished, &app, &QCoreApplication::quit,
                     Qt::QueuedConnection);
    controller.startup();

    return app.exec();
}
