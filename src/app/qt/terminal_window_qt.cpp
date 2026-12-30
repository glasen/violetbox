// SPDX-License-Identifier: GPL-2.0-or-later
#include "app/qt/terminal_window_qt.h"

#include <QApplication>
#include <QClipboard>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QKeyEvent>
#include <QLayout>
#include <QMenuBar>
#include <QPainter>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace vb::app {

TerminalView::TerminalView(Terminal& terminal, Send send, QWidget* parent)
    : QWidget(parent), terminal_(terminal), send_(std::move(send)) {
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_OpaquePaintEvent);
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setStyleHint(QFont::Monospace);
    normal_size_ = font.pointSizeF() > 0 ? font.pointSizeF() : 10;
    setFont(font);
    measure();
    connect(&blink_, &QTimer::timeout, this, [this] {
        cursor_on_ = !cursor_on_;
        update();
    });
}

void TerminalView::measure() {
    const QFontMetricsF m(font());
    cell_w_ = std::max(1, static_cast<int>(std::ceil(m.horizontalAdvance('M'))));
    cell_h_ = std::max(1, static_cast<int>(std::ceil(m.height())));
    ascent_ = static_cast<int>(std::ceil(m.ascent()));
    setFixedSize(sizeHint());
}

QSize TerminalView::sizeHint() const { return {cell_w_ * Terminal::kCols + 8, cell_h_ * Terminal::kRows + 8}; }

void TerminalView::zoom(int steps) {
    QFont f = font();
    f.setPointSizeF(steps ? std::clamp(f.pointSizeF() + steps, 6.0, 32.0) : normal_size_);
    setFont(f);
    measure();
    window()->adjustSize();
}

void TerminalView::refresh() {
    scroll_ = std::min(scroll_, static_cast<int>(terminal_.scrollback().size()));
    update();
}

void TerminalView::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const QColor normal(204, 204, 204), bright(255, 255, 255), black(0, 0, 0);
    p.fillRect(rect(), black);
    const int history = static_cast<int>(terminal_.scrollback().size());
    for (int r = 0; r < Terminal::kRows; ++r) {
        const int index = history - scroll_ + r;  // into history followed by the screen
        const Terminal::Cell* cells = index < history ? terminal_.scrollback()[static_cast<std::size_t>(index)].data()
                                                      : &terminal_.at(index - history, 0);
        const int y = 4 + r * cell_h_;
        for (int c = 0; c < Terminal::kCols; ++c) {
            const auto [ch, attr] = cells[c];
            QColor fg = attr & Terminal::kBold ? bright : normal, bg = black;
            if (attr & Terminal::kReverse) std::swap(fg, bg);
            const bool here = terminal_.cursor_visible() && r == terminal_.cursor_row() + scroll_ && c == terminal_.cursor_col();
            if (here && hasFocus() && cursor_on_) std::swap(fg, bg);
            const QRect cell(4 + c * cell_w_, y, cell_w_, cell_h_);
            if (bg != black) p.fillRect(cell, bg);
            p.setPen(fg);
            if (ch != ' ') p.drawText(QPoint(cell.x(), y + ascent_), QString(QLatin1Char(ch)));
            if (attr & Terminal::kUnderline) p.drawLine(cell.bottomLeft(), cell.bottomRight());
            if (here && !hasFocus()) p.drawRect(cell.adjusted(0, 0, -1, -1));
        }
    }
    if (scroll_) {
        const QString text = QString(" %1 lines up ").arg(scroll_);
        const QRect box(width() - 4 - cell_w_ * static_cast<int>(text.size()), 0, cell_w_ * static_cast<int>(text.size()), cell_h_ + 4);
        p.fillRect(box, QColor(70, 90, 130));
        p.setPen(bright);
        p.drawText(box, Qt::AlignCenter, text);
    }
}

void TerminalView::type(const std::string& bytes) {
    if (bytes.empty()) return;
    scroll_ = 0;
    cursor_on_ = true;
    send_(bytes);
}

void TerminalView::scroll(int lines) {
    scroll_ = std::clamp(scroll_ + lines, 0, static_cast<int>(terminal_.scrollback().size()));
    update();
}

bool TerminalView::event(QEvent* event) {
    if (event->type() == QEvent::ShortcutOverride) {
        const auto* key = static_cast<QKeyEvent*>(event);
        if (!((key->modifiers() & Qt::ControlModifier) && (key->modifiers() & Qt::ShiftModifier))) event->accept();
        return true;
    }
    return QWidget::event(event);
}

void TerminalView::keyPressEvent(QKeyEvent* event) {
    const bool ctrl = event->modifiers() & Qt::ControlModifier, shift = event->modifiers() & Qt::ShiftModifier;
    if (shift && !ctrl && (event->key() == Qt::Key_PageUp || event->key() == Qt::Key_PageDown)) {
        scroll(event->key() == Qt::Key_PageUp ? Terminal::kRows - 1 : 1 - Terminal::kRows);
        return;
    }
    switch (event->key()) {
        case Qt::Key_Return: case Qt::Key_Enter: type("\r"); return;
        case Qt::Key_Backspace: type("\x08"); return;
        case Qt::Key_Tab: type("\t"); return;
        case Qt::Key_Escape: type("\x1B"); return;
        case Qt::Key_Up: type("\x1B[A"); return;
        case Qt::Key_Down: type("\x1B[B"); return;
        case Qt::Key_Right: type("\x1B[C"); return;
        case Qt::Key_Left: type("\x1B[D"); return;
        case Qt::Key_Home: type("\x1B[H"); return;
        case Qt::Key_Delete: type("\x7F"); return;
        default: break;
    }
    if (ctrl && !(event->modifiers() & Qt::AltModifier)) {
        const int k = event->key();
        if (k >= Qt::Key_A && k <= Qt::Key_Z) type(std::string(1, static_cast<char>(k - Qt::Key_A + 1)));
        else if (k == Qt::Key_BracketLeft) type("\x1B");
        else if (k == Qt::Key_Backslash) type("\x1C");
        else if (k == Qt::Key_BracketRight) type("\x1D");
        else if (k == Qt::Key_Space || k == Qt::Key_2) type(std::string(1, '\0'));
        return;
    }
    type(event->text().toLatin1().toStdString());
}

void TerminalView::wheelEvent(QWheelEvent* event) { scroll(event->angleDelta().y() / 40); }

void TerminalView::focusInEvent(QFocusEvent*) {
    cursor_on_ = true;
    blink_.start(530);
    update();
}

void TerminalView::focusOutEvent(QFocusEvent*) {
    blink_.stop();
    update();
}

void TerminalView::copy() {
    const std::string text = terminal_.screen_text();
    QApplication::clipboard()->setText(QString::fromLatin1(text.data(), static_cast<qsizetype>(text.size())));
}

void TerminalView::paste() {
    QString text = QApplication::clipboard()->text();
    text.replace("\r\n", "\r").replace('\n', '\r');  // lines end as typed
    type(text.toLatin1().toStdString());
}

QtTerminalWindow::QtTerminalWindow(const QString& title, TerminalView::Send send, QWidget* parent)
    : QMainWindow(parent, Qt::Window), view_(new TerminalView(terminal_, send)) {
    setWindowTitle(title);
    setCentralWidget(view_);
    setAttribute(Qt::WA_QuitOnClose, false);
    terminal_.set_reply(send);
    QMenu* edit = menuBar()->addMenu("Edit");
    edit->addAction("Copy Screen", QKeySequence("Ctrl+Shift+C"), view_, &TerminalView::copy);
    edit->addAction("Paste", QKeySequence("Ctrl+Shift+V"), view_, &TerminalView::paste);
    edit->addSeparator();
    edit->addAction("Clear", this, &QtTerminalWindow::clear);
    QMenu* view = menuBar()->addMenu("View");
    view->addAction("Larger", view_, [this] { view_->zoom(2); });
    view->addAction("Smaller", view_, [this] { view_->zoom(-2); });
    view->addAction("Normal Size", view_, [this] { view_->zoom(0); });
    layout()->setSizeConstraint(QLayout::SetFixedSize);
}

void QtTerminalWindow::feed(const QByteArray& bytes) {
    for (char c : bytes) terminal_.feed(static_cast<u8>(c));
    view_->refresh();
}

void QtTerminalWindow::clear() {
    terminal_.reset();
    view_->refresh();
}

void QtTerminalWindow::showEvent(QShowEvent* event) {
    QMainWindow::showEvent(event);
    view_->setFocus();
    emit visibility_changed(true);
}

void QtTerminalWindow::hideEvent(QHideEvent* event) {
    QMainWindow::hideEvent(event);
    emit visibility_changed(false);
}

}  // namespace vb::app
