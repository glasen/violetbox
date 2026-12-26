// SPDX-License-Identifier: GPL-2.0-or-later
#include "app/qt/window_frame.h"

#include <QApplication>
#include <QHoverEvent>
#include <QImage>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QStyleHints>
#include <QWindow>

#include <algorithm>
#include <cmath>

#include "app/qt/irix_style.h"

namespace sg::app {

namespace {

constexpr int kBorder = 8;   // with its black outlines
constexpr int kTitle = 24;   // with the black line below
constexpr int kButton = 24;  // the buttons' width
constexpr int kCorner = 30;  // how far a corner reaches along the border

struct Shades {
    QColor light, face, dark;
};
const Shades kActive{0xFFE9E7DE, 0xFFC5C1AA, 0xFF8B8777};
const Shades kInactive{0xFFDCDCDC, 0xFFAAAAAA, 0xFF737373};

// 4Dwm softens its bevels with every second pixel of the next shade.
QBrush mixed(const QColor& a, const QColor& b) {
    QImage dots(2, 2, QImage::Format_RGB32);
    dots.setPixelColor(0, 0, a);
    dots.setPixelColor(1, 1, a);
    dots.setPixelColor(1, 0, b);
    dots.setPixelColor(0, 1, b);
    return QBrush(dots);
}

// A raised piece of the title bar.
void draw_piece(QPainter& p, const QRect& r, const Shades& s, bool down) {
    const QColor &upper = down ? s.dark : s.light, &lower = down ? s.light : s.dark;
    const QBrush soft_upper = mixed(upper, s.face), soft_lower = mixed(lower, s.face);
    p.fillRect(r, s.face);
    p.fillRect(r.left() + 1, r.bottom() - 1, r.width() - 2, 1, soft_lower);
    p.fillRect(r.right() - 1, r.top() + 1, 1, r.height() - 2, soft_lower);
    p.fillRect(r.left() + 1, r.top() + 1, r.width() - 2, 1, soft_upper);
    p.fillRect(r.left() + 1, r.top() + 1, 1, r.height() - 2, soft_upper);
    p.fillRect(r.left(), r.bottom(), r.width(), 1, lower);
    p.fillRect(r.right(), r.top(), 1, r.height(), lower);
    p.fillRect(r.left(), r.top(), r.width(), 1, upper);
    p.fillRect(r.left(), r.top(), 1, r.height(), upper);
}

// One side of the border, `across` its short direction.
void draw_side(QPainter& p, const QRect& r, const Shades& s, bool level) {
    const QBrush soft_light = mixed(s.light, s.face), soft_dark = mixed(s.dark, s.face);
    p.fillRect(r, s.face);
    if (level) {
        p.fillRect(r.left(), r.top(), r.width(), 1, s.light);
        p.fillRect(r.left(), r.top() + 1, r.width(), 1, soft_light);
        p.fillRect(r.left(), r.bottom() - 1, r.width(), 2, soft_dark);
    } else {
        p.fillRect(r.left(), r.top(), 1, r.height(), s.light);
        p.fillRect(r.left() + 1, r.top(), 1, r.height(), soft_light);
        p.fillRect(r.right() - 1, r.top(), 2, r.height(), soft_dark);
    }
}

void draw_outline(QPainter& p, const QRect& r) {
    p.fillRect(r.left(), r.top(), r.width(), 1, Qt::black);
    p.fillRect(r.left(), r.bottom(), r.width(), 1, Qt::black);
    p.fillRect(r.left(), r.top(), 1, r.height(), Qt::black);
    p.fillRect(r.right(), r.top(), 1, r.height(), Qt::black);
}

// The picture on a button: a small raised box with a black shadow.
void draw_box(QPainter& p, QRect r) {
    const QRect shadow = r.translated(1, 1);
    p.fillRect(shadow.right(), shadow.top(), 1, shadow.height(), Qt::black);
    p.fillRect(shadow.left(), shadow.bottom(), shadow.width(), 1, Qt::black);
    draw_outline(p, r);
}

}  // namespace

void WindowFrame::attach(QWidget* window) {
    if (!window->findChild<WindowFrame*>(QString(), Qt::FindDirectChildrenOnly)) new WindowFrame(window);
}

void WindowFrame::attach_to_all() {
    class Watcher : public QObject {
        using QObject::QObject;
        bool eventFilter(QObject* object, QEvent* event) override {
            if (event->type() != QEvent::Polish || !object->isWidgetType()) return false;
            auto* w = static_cast<QWidget*>(object);
            const auto type = w->windowType();
            if (w->isWindow() && (type == Qt::Window || type == Qt::Dialog) && !w->testAttribute(Qt::WA_DontShowOnScreen)) attach(w);
            return false;
        }
    };
    qApp->installEventFilter(new Watcher(qApp));
}

WindowFrame::WindowFrame(QWidget* window) : QObject(window), window_(window), menu_(window) {
    if (window->windowHandle()) {  // made already, though not shown
        window->overrideWindowFlags(window->windowFlags() | Qt::FramelessWindowHint);
        window->windowHandle()->setFlags(window->windowFlags());
    } else {
        window->setWindowFlag(Qt::FramelessWindowHint);
    }
    window->setAttribute(Qt::WA_Hover);
    window->installEventFilter(this);

    restore_ = menu_.addAction("Restore", this, [this] { window_->showNormal(); });
    minimize_ = menu_.addAction("Minimize", this, [this] { window_->showMinimized(); });
    maximize_ = menu_.addAction("Maximize", this, [this] { window_->showMaximized(); });
    menu_.addSeparator();
    menu_.addAction("Close", this, &WindowFrame::close_soon);
    closing_.setInterval(50);
    connect(&closing_, &QTimer::timeout, this, [this] {
        if (QGuiApplication::mouseButtons() != Qt::NoButton || QApplication::activePopupWidget()) return;
        closing_.stop();
        window_->close();
    });
    menu_.installEventFilter(this);
    lay_out();
}

bool WindowFrame::resizable() const { return window_->minimumSize() != window_->maximumSize(); }

int WindowFrame::border() const { return window_->isMaximized() ? 0 : kBorder; }

void WindowFrame::lay_out() {
    const int b = border();
    if (window_->isFullScreen()) window_->setContentsMargins(0, 0, 0, 0);
    else window_->setContentsMargins(b, b + kTitle, b, b);
}

QRect WindowFrame::rect_of(Part part) const {
    const int b = border(), h = kTitle - 1, right = window_->width() - b;
    // Dialogs have only the menu button.
    const bool dialog = window_->windowType() == Qt::Dialog;
    const int maximize = dialog || !resizable() ? 0 : kButton + 1, minimize = dialog ? 0 : kButton + 1;
    switch (part) {
        case Part::Menu: return {b, b, kButton, h};
        case Part::Maximize: return {right - maximize, b, maximize, h};
        case Part::Minimize: return {right - maximize - minimize, b, minimize, h};
        case Part::Title: return {b + kButton, b, right - maximize - minimize - b - kButton, h};
        default: return {};
    }
}

WindowFrame::Part WindowFrame::part_at(QPoint at) const {
    if (window_->isFullScreen() || !window_->rect().contains(at) || window_->contentsRect().contains(at)) return Part::None;
    for (Part part : {Part::Menu, Part::Minimize, Part::Maximize, Part::Title})
        if (rect_of(part).contains(at)) return part;
    return Part::Border;
}

Qt::Edges WindowFrame::edges_at(QPoint at) const {
    Qt::Edges edges;
    if (part_at(at) != Part::Border || !resizable() || window_->isMaximized()) return edges;
    const int w = window_->width(), h = window_->height();
    const bool side = at.x() < kBorder || at.x() >= w - kBorder, end = at.y() < kBorder || at.y() >= h - kBorder;
    if (!side && !end) return edges;  // the line below the title
    if (at.x() < (end ? kCorner : kBorder)) edges |= Qt::LeftEdge;
    else if (at.x() >= w - (end ? kCorner : kBorder)) edges |= Qt::RightEdge;
    if (at.y() < (side ? kCorner : kBorder)) edges |= Qt::TopEdge;
    else if (at.y() >= h - (side ? kCorner : kBorder)) edges |= Qt::BottomEdge;
    return edges;
}

void WindowFrame::show_cursor(QPoint at) {
    const Qt::Edges e = edges_at(at);
    if (!e) {
        if (own_cursor_) window_->unsetCursor();
        own_cursor_ = false;
        return;
    }
    const bool level = e & (Qt::LeftEdge | Qt::RightEdge), upright = e & (Qt::TopEdge | Qt::BottomEdge);
    const bool falling = e == (Qt::LeftEdge | Qt::TopEdge) || e == (Qt::RightEdge | Qt::BottomEdge);
    window_->setCursor(!upright ? Qt::SizeHorCursor : !level ? Qt::SizeVerCursor : falling ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor);
    own_cursor_ = true;
}

void WindowFrame::toggle_maximized() {
    if (window_->isMaximized()) window_->showNormal();
    else window_->showMaximized();
}

// Once the button is up and the menu gone: GNOME Shell 50 crashes, and the
// whole session with it, when a press closes a menu and the window vanishes
// before the button is released.
void WindowFrame::close_soon() { closing_.start(); }

void WindowFrame::open_menu(QPoint at) {
    const bool dialog = window_->windowType() == Qt::Dialog, maximized = window_->isMaximized();
    restore_->setVisible(!dialog);
    minimize_->setVisible(!dialog);
    maximize_->setVisible(!dialog);
    restore_->setEnabled(maximized);
    maximize_->setEnabled(!maximized && resizable());
    menu_opened_.start();
    menu_.popup(window_->mapToGlobal(at));
}

bool WindowFrame::press(const QMouseEvent* event) {
    const QPoint at = event->position().toPoint();
    const Part part = part_at(at);
    if (part == Part::None) return false;
    const bool again = event->type() == QEvent::MouseButtonDblClick;
    if (event->button() == Qt::RightButton && part != Part::Border) {
        menu_by_button_ = false;
        open_menu(at);
    } else if (event->button() == Qt::LeftButton) {
        if (part == Part::Menu) {
            menu_by_button_ = true;
            open_menu(rect_of(Part::Menu).bottomLeft() + QPoint(0, 1));
        } else if (part == Part::Title && again) {
            if (window_->windowType() != Qt::Dialog && resizable()) toggle_maximized();
        } else if (part == Part::Border) {
            if (const Qt::Edges edges = edges_at(at); edges && window_->windowHandle()) window_->windowHandle()->startSystemResize(edges);
        } else {
            pressed_ = part;
            pressed_at_ = at;
            redraw();
        }
    }
    return true;
}

bool WindowFrame::eventFilter(QObject* object, QEvent* event) {
    if (object == &menu_) {
        // A second click on the menu button closes the window, as a double
        // click on it did in 4Dwm.
        if (event->type() != QEvent::MouseButtonPress && event->type() != QEvent::MouseButtonDblClick) return false;
        const auto* mouse = static_cast<QMouseEvent*>(event);
        if (!menu_by_button_ || menu_.rect().contains(mouse->position().toPoint()) ||
            !rect_of(Part::Menu).contains(window_->mapFromGlobal(mouse->globalPosition().toPoint())))
            return false;
        const bool close = menu_opened_.elapsed() < QGuiApplication::styleHints()->mouseDoubleClickInterval();
        menu_.close();
        if (close) close_soon();
        return true;
    }
    if (object != window_) return false;
    switch (event->type()) {
        case QEvent::Paint:
            if (!window_->isFullScreen() && !QRegion(static_cast<QPaintEvent*>(event)->region()).subtracted(window_->contentsRect()).isEmpty())
                paint();
            return false;
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick: return press(static_cast<QMouseEvent*>(event));
        case QEvent::MouseMove: {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            if (pressed_ == Part::None) return false;
            if (pressed_ == Part::Title && (mouse->position().toPoint() - pressed_at_).manhattanLength() >= QApplication::startDragDistance()) {
                pressed_ = Part::None;
                if (window_->windowHandle()) window_->windowHandle()->startSystemMove();
            }
            return true;
        }
        case QEvent::MouseButtonRelease: {
            if (pressed_ == Part::None) return false;
            const Part part = part_at(static_cast<QMouseEvent*>(event)->position().toPoint()) == pressed_ ? pressed_ : Part::None;
            pressed_ = Part::None;
            redraw();
            if (part == Part::Minimize) window_->showMinimized();
            else if (part == Part::Maximize) toggle_maximized();
            return true;
        }
        case QEvent::HoverMove: show_cursor(static_cast<QHoverEvent*>(event)->position().toPoint()); return false;
        case QEvent::HoverLeave: show_cursor({-1, -1}); return false;
        case QEvent::WindowStateChange:
        case QEvent::Resize:  // the state may only be settled by then
            lay_out();
            redraw();
            return false;
        case QEvent::ActivationChange:
        case QEvent::WindowTitleChange: redraw(); return false;
        default: return false;
    }
}

void WindowFrame::redraw() { window_->update(QRegion(window_->rect()).subtracted(window_->contentsRect())); }

void WindowFrame::paint() {
    // In whole pixels of the screen, so that the pattern stays even: `unit`
    // of them to one of 4Dwm's.
    QPainter p(window_);
    const double ratio = window_->devicePixelRatioF();
    const double unit = std::max(1.0, std::floor(ratio + 0.25));
    auto to_units = [&](const QRect& r) {
        const auto at = [&](int v) { return static_cast<int>(std::lround(v * ratio / unit)); };
        return QRect(QPoint(at(r.left()), at(r.top())), QPoint(at(r.left() + r.width()) - 1, at(r.top() + r.height()) - 1));
    };
    p.save();
    p.scale(unit / ratio, unit / ratio);
    const Shades& s = window_->isActiveWindow() ? kActive : kInactive;
    const int b = border();
    if (b) {
        const QRect all = to_units(window_->rect()), in = to_units(window_->rect().adjusted(b, b, -b, -b));
        const int left = in.left() - 1, top = in.top() - 1, right = in.right() + 1, bottom = in.bottom() + 1;  // the inner outline
        draw_side(p, QRect(QPoint(1, 1), QPoint(left - 1, all.bottom() - 1)), s, false);
        draw_side(p, QRect(QPoint(right + 1, 1), QPoint(all.right() - 1, all.bottom() - 1)), s, false);
        draw_side(p, QRect(QPoint(1, 1), QPoint(all.right() - 1, top - 1)), s, true);
        draw_side(p, QRect(QPoint(1, bottom + 1), QPoint(all.right() - 1, all.bottom() - 1)), s, true);
        p.fillRect(1, 1, 1, all.height() - 2, s.light);
        p.fillRect(all.right() - 1, 2, 1, all.height() - 3, s.dark);
        if (resizable()) {  // where the corners end
            const int c = to_units({0, 0, kCorner, kCorner}).width();
            for (const int x : {c, all.right() - c}) {
                for (const QRect& r : {QRect(x, 2, 1, top - 2), QRect(x, bottom + 2, 1, all.bottom() - bottom - 2)}) {
                    p.fillRect(r, s.dark);
                    p.fillRect(r.translated(1, 0), s.light);
                }
            }
            for (const int y : {c, all.bottom() - c}) {
                for (const QRect& r : {QRect(2, y, left - 2, 1), QRect(right + 2, y, all.right() - right - 2, 1)}) {
                    p.fillRect(r, s.dark);
                    p.fillRect(r.translated(0, 1), s.light);
                }
            }
        }
        draw_outline(p, all);
        draw_outline(p, in.adjusted(-1, -1, 1, 1));
    }
    const QRect title = rect_of(Part::Title);
    p.fillRect(to_units({b, b + kTitle - 1, window_->width() - 2 * b, 1}), Qt::black);
    for (Part part : {Part::Menu, Part::Title, Part::Minimize, Part::Maximize}) {
        const QRect r = to_units(rect_of(part));
        if (r.isEmpty()) continue;
        draw_piece(p, r, s, pressed_ == part && part != Part::Title);
        const QPoint c = r.center();
        if (part == Part::Menu) draw_box(p, QRect(c.x() - 7, c.y() - 1, 15, 4));
        else if (part == Part::Minimize) draw_box(p, QRect(c.x() - 2, c.y() - 1, 4, 4));
        else if (part == Part::Maximize) draw_box(p, QRect(c.x() - 7, c.y() - 7, 14, 15));
    }
    p.restore();
    p.setFont(irix::font(14, true, true));
    p.setPen(Qt::black);
    const QRect text = title.adjusted(14, 0, -8, 0);
    p.drawText(text, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
               p.fontMetrics().elidedText(window_->windowTitle(), Qt::ElideRight, text.width()));
}

}  // namespace sg::app
