// SPDX-License-Identifier: GPL-2.0-or-later
#include "app/qt/window.h"

#include <QApplication>
#include <QIcon>
#include <QProxyStyle>
#include <QTimer>

#include <cstdlib>
#include <memory>

#include "app/qt/machines_window.h"
#include "app/qt/main_window.h"

namespace vb::app {

namespace {

// The desktop's own style, but Alt alone must not move the focus to the menu bar.
class Style : public QProxyStyle {
public:
    int styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget, QStyleHintReturn* data) const override {
        return hint == SH_MenuBar_AltKeyNavigation ? 0 : QProxyStyle::styleHint(hint, option, widget, data);
    }
};

template <class Window>
int run(Window& window, volatile std::sig_atomic_t& stop, volatile std::sig_atomic_t& next_disc) {
    QTimer signals_timer;
    QObject::connect(&signals_timer, &QTimer::timeout, &window, [&] {
        if (stop) {
            stop = 0;
            QApplication::exit(0);
        }
        if (next_disc) {
            next_disc = 0;
            window.next_disc();
        }
    });
    signals_timer.start(100);
    const int result = QApplication::exec();
    window.finish();
    return result;
}

}  // namespace

int run_window(Settings settings, const WindowOptions& options, volatile std::sig_atomic_t& stop,
               volatile std::sig_atomic_t& next_disc) {
    // Qt ends the program if it finds no display.
    if (!std::getenv("WAYLAND_DISPLAY") && !std::getenv("DISPLAY") && !std::getenv("QT_QPA_PLATFORM")) return -1;
    static int argc = 1;
    static char name[] = "violetbox";
    static char* argv[] = {name, nullptr};
    QApplication app(argc, argv);
    QApplication::setApplicationName("Violetbox");
    QGuiApplication::setDesktopFileName(name);  // GNOME takes a window's icon from this .desktop file
    QApplication::setWindowIcon(QIcon(":/icon.png"));
    QApplication::setQuitOnLastWindowClosed(false);
    app.setStyle(new Style);
    if (options.list) {
        MachinesWindow window(options);
        window.show();
        return run(window, stop, next_disc);
    }
    MainWindow window(std::move(settings), options);
    QObject::connect(&window, &MainWindow::closed, &app, &QApplication::quit, Qt::QueuedConnection);
    window.start();
    return run(window, stop, next_disc);
}

}  // namespace vb::app
