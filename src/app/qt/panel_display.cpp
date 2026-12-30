// SPDX-License-Identifier: GPL-2.0-or-later
#include "app/qt/panel_display.h"

#include <QFontDatabase>
#include <QPainter>

namespace vb::app {

namespace {
constexpr int kColumns = 20, kMargin = 4, kBar = 6, kGap = 2;
const QColor kGlass(0xA8, 0xB8, 0x78), kInk(0x20, 0x28, 0x10), kUnlit(0x98, 0xA8, 0x6A);
}  // namespace

PanelDisplay::PanelDisplay() {
    QFont f = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    f.setPointSizeF(font().pointSizeF() * 0.9);
    setFont(f);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

int PanelDisplay::bars_width() const { return static_cast<int>(shown_.bars.size()) * (kBar + kGap); }

QSize PanelDisplay::sizeHint() const {
    return {fontMetrics().horizontalAdvance('M') * kColumns + bars_width() + 3 * kMargin,
            std::max(fontMetrics().height(), int{Machine::PanelDisplay::kFullBar}) + 2};
}

void PanelDisplay::show_display(const Machine::PanelDisplay& d) {
    if (d == shown_) return;
    shown_ = d;
    QString tip = "The display on the machine's front panel";
    for (std::size_t i = 0; i < d.bars.size(); ++i)
        tip += QString("\nProcessor %1: %2%").arg(i).arg(d.bars[i] * 100 / Machine::PanelDisplay::kFullBar);
    setToolTip(tip);
    updateGeometry();
    update();
}

void PanelDisplay::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), kGlass);
    const int bars = width() - kMargin - bars_width();
    const QString text = QString::fromStdString(shown_.processors.empty() ? shown_.text : shown_.text + " " + shown_.processors);
    p.setPen(kInk);
    p.drawText(QRect(kMargin, 0, bars - 2 * kMargin, height()), Qt::AlignVCenter | Qt::AlignLeft, text);
    const int top = (height() - Machine::PanelDisplay::kFullBar) / 2;
    for (int i = 0; i < static_cast<int>(shown_.bars.size()); ++i) {
        const int h = shown_.bars[static_cast<std::size_t>(i)], x = bars + i * (kBar + kGap);
        p.fillRect(x, top, kBar, Machine::PanelDisplay::kFullBar, kUnlit);
        p.fillRect(x, top + Machine::PanelDisplay::kFullBar - h, kBar, h, kInk);
    }
}

}  // namespace vb::app
