// SPDX-License-Identifier: GPL-2.0-or-later
// Shows the machine's screen, and hands it the keyboard and mouse.
#pragma once

#include <QImage>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLWidget>

#include <set>

#include "app/qt/emulation.h"

namespace sg::app {

class ScreenWidget : public QOpenGLWidget, private QOpenGLFunctions {
    Q_OBJECT

public:
    explicit ScreenWidget(Emulation& emulation, QWidget* parent = nullptr);
    ~ScreenWidget() override;

    const QImage& picture() const { return picture_; }
    void set_text(const QString& text);  // shown while there is no picture
    void set_guest_pointer(bool shown);  // the system draws a pointer: hide the host's
    void release_keys();

signals:
    void hotkey(char letter);  // Ctrl+Alt+letter, kept from the machine

protected:
    void initializeGL() override;
    void paintGL() override;
    void mouseMoveEvent(QMouseEvent* event) override { mouse(event); }
    void mousePressEvent(QMouseEvent* event) override { mouse(event); }
    void mouseReleaseEvent(QMouseEvent* event) override { mouse(event); }
    void mouseDoubleClickEvent(QMouseEvent* event) override { mouse(event); }
    void wheelEvent(QWheelEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    bool focusNextPrevChild(bool) override { return false; }  // Tab is for the machine
    bool event(QEvent* event) override;

private:
    void mouse(QMouseEvent* event);
    QRectF picture_area() const;  // in the widget's coordinates
    void choose_cursor();

    Emulation& emulation_;
    QImage picture_;
    QString text_;
    QSize texture_size_;
    QOpenGLShaderProgram program_;
    GLuint texture_ = 0;
    bool guest_pointer_ = false;
    int wheel_ = 0;  // movement not yet sent: less than a step
    std::set<SDL_Scancode> keys_down_;
};

}  // namespace sg::app
