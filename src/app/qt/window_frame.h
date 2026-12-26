// SPDX-License-Identifier: GPL-2.0-or-later
// The frame of a window as IRIX's window manager 4Dwm drew it, drawn by the
// program itself inside the window: a border to resize it by and a title bar.
#pragma once

#include <QElapsedTimer>
#include <QMenu>
#include <QPointer>
#include <QTimer>

class QMouseEvent;
class QPainter;

namespace sg::app {

class WindowFrame : public QObject {
    Q_OBJECT

public:
    static void attach(QWidget* window);  // best before it is first shown
    static void attach_to_all();          // to every window and dialog, as it appears

protected:
    bool eventFilter(QObject* object, QEvent* event) override;

private:
    enum class Part { None, Menu, Title, Minimize, Maximize, Border };

    explicit WindowFrame(QWidget* window);
    bool resizable() const;
    int border() const;
    void lay_out();
    QRect rect_of(Part part) const;
    Part part_at(QPoint at) const;
    Qt::Edges edges_at(QPoint at) const;
    void show_cursor(QPoint at);
    bool press(const QMouseEvent* event);
    void open_menu(QPoint at);
    void toggle_maximized();
    void close_soon();
    void paint();
    void redraw();

    QWidget* window_;
    QMenu menu_;
    QAction *restore_, *minimize_, *maximize_;
    Part pressed_ = Part::None;
    QPoint pressed_at_;
    QElapsedTimer menu_opened_;
    QTimer closing_;
    bool menu_by_button_ = false, own_cursor_ = false;
};

}  // namespace sg::app
