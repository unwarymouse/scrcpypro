#include "sp/Settings.h"
#include "sp/Version.h"
#include "sp/ui/AppController.h"
#include "sp/ui/AudioOutput.h"
#include "sp/ui/Theme.h"

#include <QApplication>
#include <QTimer>

#include <cstdio>
#include <cstring>

int main(int argc, char* argv[])
{
    // Build checks for scripts, without a window or a platform plugin: --self-test prints the
    // version; --audio-test opens the default audio output as a tab would, plays 0.2 s of silence
    // and says how it went (exit code 1 only when there is an output that cannot be opened).
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--self-test") == 0) {
            std::printf("%s\n", sp::kAppVersion);
            return 0;
        }
        if (std::strcmp(argv[i], "--audio-test") == 0) {
            QCoreApplication core(argc, argv);
            sp::ui::AudioOutput out;
            QString note;
            QObject::connect(&out, &sp::ui::AudioOutput::log, &core, [&note](const QString& line) { note = line; });
            out.start(48000, 2);
            const bool playing = out.isPlaying();
            if (playing) {
                out.write(QByteArray(48000 * 4 / 5, 0));
                QTimer::singleShot(300, &core, &QCoreApplication::quit);
                core.exec();
            }
            const QString text = playing ? QStringLiteral("audio output: ok (%1)").arg(out.deviceName()) : note;
            std::printf("%s\n", text.toUtf8().constData());
            return playing || out.deviceName().isEmpty() ? 0 : 1;
        }
    }

    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("scrcpy pro"));
    QApplication::setOrganizationName(QStringLiteral("scrcpy_pro"));
    // Wayland compositors find the window's icon through the desktop entry of this name
    // (written by tools/linux/install_launcher.sh); it has no effect on Windows.
    QGuiApplication::setDesktopFileName(QStringLiteral("scrcpy_pro"));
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
