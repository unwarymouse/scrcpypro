#pragma once

#include <QString>
#include <QWidget>

namespace sp::ui {

// Auto-dismissing 320x84 notification; live toasts stack upwards from the bottom-right corner of
// the primary screen and close the gap when one expires. Never takes focus, never quits the app.
class Toast : public QWidget {
    Q_OBJECT
public:
    static void show(const QString& title, const QString& message, int ms = 3500);

    ~Toast() override;   // leaves the stack however it dies (dismissed or deleted by someone else)

private:
    Toast(const QString& title, const QString& message);
    static void restack();
    void dismiss();
};

} // namespace sp::ui
