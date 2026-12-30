// SPDX-License-Identifier: GPL-2.0-or-later
// A window showing one serial port's terminal, with the keyboard typing into
// the port. Closing it hides it; the terminal keeps receiving.
#pragma once

#include <QMainWindow>
#include <QTimer>

#include <functional>
#include <string>

#include "app/terminal.h"

namespace vb::app {

class TerminalView : public QWidget {
    Q_OBJECT

public:
    using Send = std::function<void(const std::string&)>;
    TerminalView(Terminal& terminal, Send send, QWidget* parent = nullptr);

    void refresh();  // after the terminal was fed
    void copy();
    void paste();
    void zoom(int steps);  // 0: back to the normal size

protected:
    QSize sizeHint() const override;
    void paintEvent(QPaintEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    bool focusNextPrevChild(bool) override { return false; }
    bool event(QEvent* event) override;

private:
    void type(const std::string& bytes);
    void scroll(int lines);
    void measure();

    Terminal& terminal_;
    Send send_;
    QTimer blink_;
    double normal_size_ = 0;
    int cell_w_ = 8, cell_h_ = 16, ascent_ = 12;
    int scroll_ = 0;  // lines scrolled back into history
    bool cursor_on_ = true;
};

class QtTerminalWindow : public QMainWindow {
    Q_OBJECT

public:
    QtTerminalWindow(const QString& title, TerminalView::Send send, QWidget* parent = nullptr);

    void feed(const QByteArray& bytes);
    void clear();

signals:
    void visibility_changed(bool visible);

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    Terminal terminal_;
    TerminalView* view_;
};

}  // namespace vb::app
