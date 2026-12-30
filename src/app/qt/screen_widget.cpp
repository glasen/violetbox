// SPDX-License-Identifier: GPL-2.0-or-later
#include "app/qt/screen_widget.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace vb::app {

namespace {

// Linux key codes (what Wayland and X11 report, less 8) by position.
SDL_Scancode scancode_of(unsigned code) {
    static constexpr SDL_Scancode kFirst[] = {
        SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_ESCAPE, SDL_SCANCODE_1, SDL_SCANCODE_2, SDL_SCANCODE_3, SDL_SCANCODE_4,
        SDL_SCANCODE_5, SDL_SCANCODE_6, SDL_SCANCODE_7, SDL_SCANCODE_8, SDL_SCANCODE_9, SDL_SCANCODE_0,
        SDL_SCANCODE_MINUS, SDL_SCANCODE_EQUALS, SDL_SCANCODE_BACKSPACE, SDL_SCANCODE_TAB, SDL_SCANCODE_Q,
        SDL_SCANCODE_W, SDL_SCANCODE_E, SDL_SCANCODE_R, SDL_SCANCODE_T, SDL_SCANCODE_Y, SDL_SCANCODE_U,
        SDL_SCANCODE_I, SDL_SCANCODE_O, SDL_SCANCODE_P, SDL_SCANCODE_LEFTBRACKET, SDL_SCANCODE_RIGHTBRACKET,
        SDL_SCANCODE_RETURN, SDL_SCANCODE_LCTRL, SDL_SCANCODE_A, SDL_SCANCODE_S, SDL_SCANCODE_D, SDL_SCANCODE_F,
        SDL_SCANCODE_G, SDL_SCANCODE_H, SDL_SCANCODE_J, SDL_SCANCODE_K, SDL_SCANCODE_L, SDL_SCANCODE_SEMICOLON,
        SDL_SCANCODE_APOSTROPHE, SDL_SCANCODE_GRAVE, SDL_SCANCODE_LSHIFT, SDL_SCANCODE_BACKSLASH, SDL_SCANCODE_Z,
        SDL_SCANCODE_X, SDL_SCANCODE_C, SDL_SCANCODE_V, SDL_SCANCODE_B, SDL_SCANCODE_N, SDL_SCANCODE_M,
        SDL_SCANCODE_COMMA, SDL_SCANCODE_PERIOD, SDL_SCANCODE_SLASH, SDL_SCANCODE_RSHIFT, SDL_SCANCODE_KP_MULTIPLY,
        SDL_SCANCODE_LALT, SDL_SCANCODE_SPACE, SDL_SCANCODE_CAPSLOCK, SDL_SCANCODE_F1, SDL_SCANCODE_F2,
        SDL_SCANCODE_F3, SDL_SCANCODE_F4, SDL_SCANCODE_F5, SDL_SCANCODE_F6, SDL_SCANCODE_F7, SDL_SCANCODE_F8,
        SDL_SCANCODE_F9, SDL_SCANCODE_F10, SDL_SCANCODE_NUMLOCKCLEAR, SDL_SCANCODE_SCROLLLOCK, SDL_SCANCODE_KP_7,
        SDL_SCANCODE_KP_8, SDL_SCANCODE_KP_9, SDL_SCANCODE_KP_MINUS, SDL_SCANCODE_KP_4, SDL_SCANCODE_KP_5,
        SDL_SCANCODE_KP_6, SDL_SCANCODE_KP_PLUS, SDL_SCANCODE_KP_1, SDL_SCANCODE_KP_2, SDL_SCANCODE_KP_3,
        SDL_SCANCODE_KP_0, SDL_SCANCODE_KP_PERIOD};
    static_assert(std::size(kFirst) == 84);
    if (code < std::size(kFirst)) return kFirst[code];
    switch (code) {
        case 86: return SDL_SCANCODE_NONUSBACKSLASH;
        case 87: return SDL_SCANCODE_F11;
        case 88: return SDL_SCANCODE_F12;
        case 96: return SDL_SCANCODE_KP_ENTER;
        case 97: return SDL_SCANCODE_RCTRL;
        case 98: return SDL_SCANCODE_KP_DIVIDE;
        case 99: return SDL_SCANCODE_PRINTSCREEN;
        case 100: return SDL_SCANCODE_RALT;
        case 102: return SDL_SCANCODE_HOME;
        case 103: return SDL_SCANCODE_UP;
        case 104: return SDL_SCANCODE_PAGEUP;
        case 105: return SDL_SCANCODE_LEFT;
        case 106: return SDL_SCANCODE_RIGHT;
        case 107: return SDL_SCANCODE_END;
        case 108: return SDL_SCANCODE_DOWN;
        case 109: return SDL_SCANCODE_PAGEDOWN;
        case 110: return SDL_SCANCODE_INSERT;
        case 111: return SDL_SCANCODE_DELETE;
        case 119: return SDL_SCANCODE_PAUSE;
        case 125: return SDL_SCANCODE_LGUI;
        case 126: return SDL_SCANCODE_RGUI;
        case 127: return SDL_SCANCODE_APPLICATION;
        default: return SDL_SCANCODE_UNKNOWN;
    }
}

SDL_Scancode scancode_of(const QKeyEvent* event) {
    return event->nativeScanCode() > 8 ? scancode_of(event->nativeScanCode() - 8) : SDL_SCANCODE_UNKNOWN;
}

}  // namespace

ScreenWidget::ScreenWidget(Emulation& emulation, QWidget* parent) : QOpenGLWidget(parent), emulation_(emulation) {
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_InputMethodEnabled, false);  // the machine takes keys, not text
    setMinimumSize(320, 256);
    connect(&emulation, &Emulation::picture_ready, this, qOverload<>(&QWidget::update));
}

ScreenWidget::~ScreenWidget() {
    makeCurrent();
    if (texture_) glDeleteTextures(1, &texture_);
    program_.removeAllShaders();
    doneCurrent();
}

void ScreenWidget::set_text(const QString& text) {
    text_ = text;
    update();
}

void ScreenWidget::set_guest_pointer(bool shown) {
    guest_pointer_ = shown;
    choose_cursor();
}

void ScreenWidget::choose_cursor() {
    const auto shape = guest_pointer_ && !picture_.isNull() ? Qt::BlankCursor : Qt::ArrowCursor;
    if (cursor().shape() != shape) setCursor(shape);
}

void ScreenWidget::initializeGL() {
    initializeOpenGLFunctions();
    program_.addShaderFromSourceCode(
        QOpenGLShader::Vertex,
        "attribute vec2 corner; varying highp vec2 at; uniform vec2 size;"
        "void main() { at = corner; gl_Position = vec4((corner.x * 2.0 - 1.0) * size.x, (1.0 - corner.y * 2.0) * size.y, 0.0, 1.0); }");
    program_.addShaderFromSourceCode(QOpenGLShader::Fragment,
                                     "varying highp vec2 at; uniform sampler2D picture;"
                                     "void main() { gl_FragColor = vec4(texture2D(picture, at).bgr, 1.0); }");
    program_.bindAttributeLocation("corner", 0);
    if (!program_.link()) qWarning("shader: %s", qPrintable(program_.log()));
    glGenTextures(1, &texture_);
    glBindTexture(GL_TEXTURE_2D, texture_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

QRectF ScreenWidget::picture_area() const {
    const QSizeF size = QSizeF(picture_.size()).scaled(QSizeF(this->size()), Qt::KeepAspectRatio);
    return {QPointF((width() - size.width()) / 2, (height() - size.height()) / 2), size};
}

void ScreenWidget::paintGL() {
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (emulation_.take_picture(picture_)) {
        choose_cursor();
        if (!picture_.isNull()) {
            glBindTexture(GL_TEXTURE_2D, texture_);
            if (texture_size_ != picture_.size()) {
                texture_size_ = picture_.size();
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, picture_.width(), picture_.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            }
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, picture_.width(), picture_.height(), GL_RGBA, GL_UNSIGNED_BYTE,
                            picture_.constBits());
        }
    }
    if (picture_.isNull()) {
        QPainter painter(this);
        painter.setPen(QColor(150, 150, 150));
        painter.drawText(rect(), Qt::AlignCenter | Qt::TextWordWrap, text_);
        return;
    }
    // Whole-number scaling stays sharp.
    const QRectF area = picture_area();
    const double k = area.width() * devicePixelRatioF() / picture_.width();
    const GLint filter = std::abs(k - std::round(k)) < 0.001 ? GL_NEAREST : GL_LINEAR;
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    static const GLfloat corners[] = {0, 0, 1, 0, 0, 1, 1, 1};
    program_.bind();
    program_.setUniformValue("picture", 0);
    program_.setUniformValue("size", QVector2D(static_cast<float>(area.width() / width()), static_cast<float>(area.height() / height())));
    program_.enableAttributeArray(0);
    program_.setAttributeArray(0, GL_FLOAT, corners, 2);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    program_.disableAttributeArray(0);
    program_.release();
}

void ScreenWidget::mouse(QMouseEvent* event) {
    event->accept();
    if (picture_.isNull()) return;
    const QRectF area = picture_area();
    const QPointF p = (event->position() - area.topLeft()) * picture_.width() / area.width();
    const auto held = event->buttons();
    const unsigned buttons = (held & Qt::LeftButton ? 1u : 0u) | (held & Qt::RightButton ? 2u : 0u) |
                             (held & Qt::MiddleButton ? 4u : 0u) | (held & Qt::BackButton ? 8u : 0u) |
                             (held & Qt::ForwardButton ? 16u : 0u);
    emulation_.mouse(std::clamp(static_cast<int>(std::floor(p.x())), 0, picture_.width() - 1),
                     std::clamp(static_cast<int>(std::floor(p.y())), 0, picture_.height() - 1), buttons);
}

void ScreenWidget::wheelEvent(QWheelEvent* event) {
    event->accept();
    wheel_ += event->angleDelta().y();
    const int steps = wheel_ / 120;
    wheel_ -= steps * 120;
    if (steps) emulation_.wheel(steps);
}

void ScreenWidget::leaveEvent(QEvent* event) {
    emulation_.mouse_left();
    QOpenGLWidget::leaveEvent(event);
}

bool ScreenWidget::event(QEvent* event) {
    if (event->type() == QEvent::ShortcutOverride) {  // the window's shortcuts belong to the machine
        event->accept();
        return true;
    }
    return QOpenGLWidget::event(event);
}

void ScreenWidget::keyPressEvent(QKeyEvent* event) {
    event->accept();
    const SDL_Scancode sc = scancode_of(event);
    constexpr auto kCtrlAlt = Qt::ControlModifier | Qt::AltModifier;
    if ((event->modifiers() & kCtrlAlt) == kCtrlAlt &&
        (sc == SDL_SCANCODE_F || sc == SDL_SCANCODE_P || sc == SDL_SCANCODE_E)) {
        if (event->isAutoRepeat()) return;
        release_keys();
        emit hotkey(sc == SDL_SCANCODE_F ? 'F' : sc == SDL_SCANCODE_P ? 'P' : 'E');
        return;
    }
    if (sc == SDL_SCANCODE_UNKNOWN) return;
    if (event->isAutoRepeat()) {
        if (keys_down_.count(sc)) emulation_.key(sc, true, true);
    } else if (keys_down_.insert(sc).second) {
        emulation_.key(sc, true, false);
    }
}

void ScreenWidget::keyReleaseEvent(QKeyEvent* event) {
    event->accept();
    if (event->isAutoRepeat()) return;
    if (const SDL_Scancode sc = scancode_of(event); keys_down_.erase(sc)) emulation_.key(sc, false, false);
}

void ScreenWidget::release_keys() {
    for (SDL_Scancode sc : keys_down_) emulation_.key(sc, false, false);
    keys_down_.clear();
}

void ScreenWidget::focusOutEvent(QFocusEvent* event) {
    release_keys();  // the releases will go to somebody else
    QOpenGLWidget::focusOutEvent(event);
}

}  // namespace vb::app
