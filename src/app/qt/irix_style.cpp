// SPDX-License-Identifier: GPL-2.0-or-later
#include "app/qt/irix_style.h"

#include <QApplication>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QStyleHints>
#include <QStyleOption>
#include <QTabWidget>

#include <algorithm>

namespace sg::app {

using namespace irix;

namespace {

constexpr int kTabSlope = 14, kMenuMargin = 12, kMenuMark = 26;

// One line of a bevel, `in` pixels from the edge: `upper` at the top and
// left, `lower` at the bottom and right.
void ring(QPainter* p, const QRect& r, int in, QRgb upper, QRgb lower) {
    const QRect q = r.adjusted(in, in, -in, -in);
    if (q.width() < 1 || q.height() < 1) return;
    p->fillRect(q.left(), q.bottom(), q.width(), 1, QColor(lower));
    p->fillRect(q.right(), q.top(), 1, q.height(), QColor(lower));
    p->fillRect(q.left(), q.top(), q.width(), 1, QColor(upper));
    p->fillRect(q.left(), q.top(), 1, q.height(), QColor(upper));
}

constexpr QRgb kBlack = 0xFF000000;

// Something that stands alone, such as a button: outlined in black, its
// corners taken off, and shaded as if rounded.
void draw_raised(QPainter* p, const QRect& r, bool down, bool located, bool enabled) {
    const QColor face(down ? kTrough : located ? kLocated : kFace);
    const QColor edge(enabled ? kBlack : kDark);
    p->fillRect(r.adjusted(1, 1, -1, -1), face);
    p->fillRect(r.left() + 1, r.top(), r.width() - 2, 1, edge);
    p->fillRect(r.left() + 1, r.bottom(), r.width() - 2, 1, edge);
    p->fillRect(r.left(), r.top() + 1, 1, r.height() - 2, edge);
    p->fillRect(r.right(), r.top() + 1, 1, r.height() - 2, edge);
    if (down) {
        ring(p, r, 1, kDark, kLight);
        ring(p, r, 2, kShadow, kFace);
    } else {
        ring(p, r, 1, kLight, kDark);
        ring(p, r, 2, located ? 0xFFF0F0F0 : 0xFFE6E6E6, kHalfDark);
    }
}

void draw_sunken(QPainter* p, const QRect& r) {
    ring(p, r, 0, kDark, kLight);
    ring(p, r, 1, kDarkest, kFace);
}

void draw_triangle(QPainter* p, const QRect& r, Qt::ArrowType way, const QColor& colour) {
    const QPointF c = QRectF(r).center();
    const double a = std::min({r.width(), r.height(), 10}) / 2.0, b = a * 0.8;
    QPolygonF t;
    switch (way) {
        case Qt::UpArrow: t << c + QPointF(-a, b) << c + QPointF(a, b) << c + QPointF(0, -b); break;
        case Qt::LeftArrow: t << c + QPointF(b, -a) << c + QPointF(b, a) << c + QPointF(-b, 0); break;
        case Qt::RightArrow: t << c + QPointF(-b, -a) << c + QPointF(-b, a) << c + QPointF(b, 0); break;
        default: t << c + QPointF(-a, -b) << c + QPointF(a, -b) << c + QPointF(0, b); break;
    }
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->setPen(Qt::NoPen);
    p->setBrush(colour);
    p->drawPolygon(t);
    p->restore();
}

// A small box; the red tick reaches out of it.
void draw_check(QPainter* p, const QRect& r, const QStyleOption* option) {
    const bool enabled = option->state & QStyle::State_Enabled;
    const QPoint o(r.left(), r.top() + (r.height() - 20) / 2);
    const QRect box(o + QPoint(1, 5), QSize(14, 14));
    p->fillRect(box, QColor(option->state & QStyle::State_MouseOver && enabled ? kLocated : kFace));
    ring(p, box, 0, enabled ? kBlack : kDark, enabled ? kBlack : kDark);
    ring(p, box, 1, kDark, kLight);
    if (option->state & QStyle::State_NoChange) p->fillRect(box.adjusted(4, 6, -4, -6), QColor(kTick));
    if (!(option->state & QStyle::State_On)) return;
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->translate(o);
    const QColor red(enabled ? kTick : kDark);
    p->setPen(QPen(red, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p->setBrush(red);
    p->drawPolygon(QPolygonF{{3.5, 10}, {7.5, 15}, {19.5, 1}, {8.5, 18.5}, {6.5, 18.5}});
    p->restore();
}

// A raised diamond, holding a blue triangle when chosen.
void draw_radio(QPainter* p, const QRect& r, const QStyleOption* option) {
    const bool enabled = option->state & QStyle::State_Enabled;
    const QPointF c = QRectF(r).center();
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->setPen(QPen(QColor(enabled ? kBlack : kDark), 1));
    p->setBrush(QColor(option->state & QStyle::State_MouseOver && enabled ? kLocated : kFace));
    p->drawPolygon(QPolygonF{c + QPointF(-7, 0), c + QPointF(0, -7), c + QPointF(7, 0), c + QPointF(0, 7)});
    if (option->state & QStyle::State_On) {
        p->setPen(Qt::NoPen);
        p->setBrush(QColor(enabled ? 0xFF2030C0 : kDark));
        p->drawPolygon(QPolygonF{c + QPointF(-3, -4), c + QPointF(5, 0), c + QPointF(-3, 4)});
    }
    p->restore();
}

// Tabs hang below their page, with sloping sides that cross the next one's.
void draw_tab(QPainter* p, const QStyleOptionTab* tab) {
    using Tab = QStyleOptionTab;
    const bool selected = tab->state & QStyle::State_Selected;
    const bool first = tab->position == Tab::Beginning || tab->position == Tab::OnlyOneTab;
    const bool last = tab->position == Tab::End || tab->position == Tab::OnlyOneTab;
    const double l = tab->rect.left() + (first ? 0 : -kTabSlope / 2) + 0.5, r = tab->rect.right() + (last ? 0 : kTabSlope / 2) + 0.5;
    const double h = tab->rect.height() - 2.0;
    // Drawn hanging down; other sides are turned to match.
    const bool above = tab->shape == QTabBar::RoundedNorth || tab->shape == QTabBar::TriangularNorth;
    p->save();
    p->translate(0, above ? tab->rect.bottom() + 1 : tab->rect.top());
    if (above) p->scale(1, -1);
    QPainterPath path(QPointF(l, -0.5));
    path.cubicTo(l + kTabSlope * 0.7, 0, l + kTabSlope * 0.4, h, l + kTabSlope * 1.2, h);
    path.lineTo(r - kTabSlope * 1.2, h);
    path.cubicTo(r - kTabSlope * 0.4, h, r - kTabSlope * 0.7, 0, r, -0.5);
    p->setRenderHint(QPainter::Antialiasing);
    const bool located = tab->state & QStyle::State_MouseOver && tab->state & QStyle::State_Enabled;
    p->fillPath(path, QColor(selected ? kFace : located ? kFace : kBackTab));
    if (selected) {
        p->save();
        p->setClipPath(path);
        p->setPen(QPen(QColor(kShadow), 2));
        QPainterPath shade(QPointF(l + kTabSlope, h - 1.5));
        shade.lineTo(r - kTabSlope * 1.2 - 1, h - 1.5);
        shade.cubicTo(r - kTabSlope * 0.4 - 2, h - 1.5, r - kTabSlope * 0.7 - 2, 0, r - 2, -0.5);
        p->drawPath(shade);
        p->restore();
    }
    p->setPen(QPen(Qt::black, 1.2));
    p->setBrush(Qt::NoBrush);
    p->drawPath(path);
    p->restore();
}

void draw_scroll_button(QPainter* p, const QRect& r, Qt::ArrowType way, bool usable, bool down) {
    if (r.isEmpty()) return;
    p->fillRect(r, QColor(kTrough));
    ring(p, r, 0, down ? kShadow : 0xFFE0E0E0, down ? 0xFFE0E0E0 : 0xFFA0A0A0);
    ring(p, r, 1, down ? kShadow : 0xFFE0E0E0, down ? 0xFFE0E0E0 : 0xFFA0A0A0);
    draw_triangle(p, r.adjusted(5, 5, -5, -5), way, QColor(usable ? 0xFF303030 : 0xFF909090));
}

}  // namespace

QFont irix::font(int pixels, bool bold, bool italic) {
    QFont f;
    f.setFamilies({"Nimbus Sans", "Helvetica", "Liberation Sans", "Arimo", "Arial"});
    f.setStyleHint(QFont::SansSerif);
    f.setPixelSize(pixels);
    f.setBold(bold);
    f.setItalic(italic);
    return f;
}

IrixStyle::IrixStyle() : QProxyStyle("Fusion") {}

void IrixStyle::apply(QApplication& app) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    app.styleHints()->setColorScheme(Qt::ColorScheme::Light);  // IRIX has no dark side
#endif
    auto* style = new IrixStyle;
    app.setStyle(style);
    app.setPalette(style->standardPalette());
    app.setFont(font(13, false, false));
    for (const char* c : {"QMenu", "QMenuBar"}) app.setFont(font(14, true, true), c);
    for (const char* c : {"QPushButton", "QTabBar", "QComboBox", "QHeaderView"}) app.setFont(font(13, true, false), c);
}

void IrixStyle::polish(QWidget* widget) {
    QProxyStyle::polish(widget);
    if (auto* tabs = qobject_cast<QTabWidget*>(widget)) tabs->setTabPosition(QTabWidget::South);
    else if (auto* label = qobject_cast<QLabel*>(widget); label && label->parentWidget()) {
        // The names of a form's fields.
        const auto* form = qobject_cast<QFormLayout*>(label->parentWidget()->layout());
        if (!form) return;
        int row = -1;
        QFormLayout::ItemRole role = QFormLayout::FieldRole;
        form->getWidgetPosition(label, &row, &role);
        if (row < 0 || role != QFormLayout::LabelRole) return;
        QFont f = label->font();
        f.setBold(true);
        label->setFont(f);
    }
}

QPalette IrixStyle::standardPalette() const {
    QPalette pal(QColor(0xFF000000), QColor(kFace), QColor(kLight), QColor(kDark), QColor(kHalfDark), QColor(0xFF000000),
                 QColor(0xFFFFFFFF), QColor(kField), QColor(kFace));
    pal.setColor(QPalette::AlternateBase, QColor(0xFFCCACAC));
    pal.setColor(QPalette::Highlight, QColor(kSelected));
    pal.setColor(QPalette::HighlightedText, Qt::black);
    pal.setColor(QPalette::PlaceholderText, QColor(0xFF6E5C5C));
    pal.setColor(QPalette::ToolTipBase, QColor(0xFFE9E7DE));
    pal.setColor(QPalette::ToolTipText, Qt::black);
    pal.setColor(QPalette::Link, QColor(0xFF2030A0));
    pal.setColor(QPalette::LinkVisited, QColor(0xFF602080));
    for (auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText, QPalette::HighlightedText})
        pal.setColor(QPalette::Disabled, role, QColor(0xFF7A7A7A));
    pal.setColor(QPalette::Disabled, QPalette::Base, QColor(kFace));
    return pal;
}

int IrixStyle::styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget, QStyleHintReturn* data) const {
    switch (hint) {
        case SH_MenuBar_AltKeyNavigation: return 0;  // Alt alone must not move the focus to the menu bar
        case SH_DialogButtonLayout: return QDialogButtonBox::WinLayout;  // together at the right
        case SH_DialogButtonBox_ButtonsHaveIcons: return 0;
        case SH_FormLayoutLabelAlignment: return Qt::AlignRight | Qt::AlignVCenter;
        case SH_EtchDisabledText: return 0;
        case SH_Menu_Scrollable: return 1;
        case SH_DrawMenuBarSeparator: return 1;  // what follows it, Help, goes to the right
        case SH_TabBar_Alignment: return Qt::AlignLeft;
        case SH_UnderlineShortcut: return 1;
        default: return QProxyStyle::styleHint(hint, option, widget, data);
    }
}

int IrixStyle::pixelMetric(PixelMetric metric, const QStyleOption* option, const QWidget* widget) const {
    switch (metric) {
        case PM_ScrollBarExtent: return 20;
        case PM_ScrollBarSliderMin: return 32;
        case PM_DefaultFrameWidth: return 2;
        case PM_ComboBoxFrameWidth: return 3;
        case PM_IndicatorWidth: case PM_IndicatorHeight: return 20;
        case PM_ExclusiveIndicatorWidth: case PM_ExclusiveIndicatorHeight: return 17;
        case PM_ButtonShiftHorizontal: case PM_ButtonShiftVertical: return 0;
        case PM_ButtonDefaultIndicator: return 0;
        case PM_MenuPanelWidth: return 3;
        case PM_MenuHMargin: case PM_MenuVMargin: return 0;
        case PM_MenuBarPanelWidth: return 2;
        case PM_MenuBarItemSpacing: return 2;
        case PM_MenuBarHMargin: return 4;
        case PM_MenuBarVMargin: return 1;
        case PM_TabBarTabShiftHorizontal: case PM_TabBarTabShiftVertical: return 0;
        case PM_TabBarBaseOverlap: return 1;
        default: return QProxyStyle::pixelMetric(metric, option, widget);
    }
}

QRect IrixStyle::subElementRect(SubElement element, const QStyleOption* option, const QWidget* widget) const {
    const QRect r = QProxyStyle::subElementRect(element, option, widget);
    return element == SE_LineEditContents ? r.adjusted(4, 0, -4, 0) : r;
}

QRect IrixStyle::subControlRect(ComplexControl control, const QStyleOptionComplex* option, SubControl part, const QWidget* widget) const {
    const QRect r = QProxyStyle::subControlRect(control, option, part, widget);
    return control == CC_ComboBox && part == SC_ComboBoxEditField ? r.adjusted(5, 0, 0, 0) : r;
}

QSize IrixStyle::sizeFromContents(ContentsType type, const QStyleOption* option, const QSize& size, const QWidget* widget) const {
    switch (type) {
        case CT_MenuBarItem: return size + QSize(20, 6);
        case CT_MenuItem: {
            const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option);
            if (!item) break;
            if (item->menuItemType == QStyleOptionMenuItem::Separator) return {10, 3};
            // The key combination has a column of its own, which the menu adds.
            const int mark = item->menuHasCheckableItems ? kMenuMark : 0;
            return {size.width() + mark + 2 * kMenuMargin + 16 + (item->text.contains('\t') ? 16 : 0),
                    std::max(size.height(), item->fontMetrics.height()) + 8};
        }
        case CT_PushButton: {
            const QSize s = QProxyStyle::sizeFromContents(type, option, size, widget);
            return {s.width() + 10, std::max(s.height(), 30)};
        }
        case CT_ComboBox: {
            const QSize s = QProxyStyle::sizeFromContents(type, option, size, widget);
            return {s.width() + 14, std::max(s.height(), 28)};
        }
        case CT_LineEdit: return QProxyStyle::sizeFromContents(type, option, size, widget).expandedTo({0, 28});
        case CT_TabBarTab: return {size.width() + kTabSlope, std::max(size.height(), 26)};
        default: break;
    }
    return QProxyStyle::sizeFromContents(type, option, size, widget);
}

void IrixStyle::drawPrimitive(PrimitiveElement element, const QStyleOption* option, QPainter* p, const QWidget* widget) const {
    const QRect& r = option->rect;
    const bool enabled = option->state & State_Enabled, down = option->state & (State_Sunken | State_On);
    const bool located = enabled && option->state & State_MouseOver;
    switch (element) {
        case PE_PanelButtonCommand: {
            const auto* button = qstyleoption_cast<const QStyleOptionButton*>(option);
            // The button that Return presses has a second outline.
            const bool chosen = button && button->features & QStyleOptionButton::DefaultButton;
            if (chosen) ring(p, r, 0, kBlack, kBlack);
            draw_raised(p, chosen ? r.adjusted(2, 2, -2, -2) : r, down, located, enabled);
            return;
        }
        case PE_PanelButtonBevel:
        case PE_PanelButtonTool:
            if (enabled && option->state & State_AutoRaise && !down && !located) return;
            draw_raised(p, r, down, located, enabled);
            return;
        case PE_FrameDefaultButton: return;
        case PE_FrameFocusRect:
            p->save();
            p->setPen(QPen(QColor(kDarkest), 1, Qt::DotLine));
            p->drawRect(r.adjusted(0, 0, -1, -1));
            p->restore();
            return;
        case PE_IndicatorCheckBox:
        case PE_IndicatorItemViewItemCheck: draw_check(p, r, option); return;
        case PE_IndicatorRadioButton: draw_radio(p, r, option); return;
        case PE_PanelLineEdit:
            p->fillRect(r, option->palette.brush(QPalette::Base));
            if (const auto* f = qstyleoption_cast<const QStyleOptionFrame*>(option); f && f->lineWidth > 0) draw_sunken(p, r);
            return;
        case PE_FrameLineEdit:
        case PE_Frame:
            if (option->state & State_Raised) ring(p, r, 0, kLight, kDark);
            else draw_sunken(p, r);
            return;
        case PE_FrameGroupBox:
            ring(p, r, 0, kDark, kLight);
            ring(p, r, 1, kLight, kDark);
            return;
        case PE_FrameTabWidget: {
            ring(p, r, 0, kLight, kFace);
            // The tabs hang from the lower edge, which the chosen one opens.
            const auto* f = qstyleoption_cast<const QStyleOptionTabWidgetFrame*>(option);
            if (!f) return;
            const QRect tab = f->selectedTabRect;
            const int y = r.bottom();
            p->fillRect(r.left(), y - 1, r.width(), 1, QColor(kShadow));
            p->fillRect(r.left(), y, r.width(), 1, Qt::black);
            const int end = tab.right() >= f->tabBarRect.right() - 1 ? tab.right() - 6 : tab.right() + 2;
            if (tab.isValid()) p->fillRect(QRect(QPoint(tab.left() + 3, y - 1), QPoint(end, y)), QColor(kFace));
            return;
        }
        case PE_FrameTabBarBase: return;
        case PE_PanelMenu: p->fillRect(r, QColor(kFace)); return;
        case PE_FrameMenu:
            ring(p, r, 0, kBlack, kBlack);
            ring(p, r, 1, kLight, kDark);
            return;
        case PE_PanelMenuBar:
        case PE_FrameStatusBarItem: return;
        case PE_PanelTipLabel:
            p->fillRect(r, option->palette.toolTipBase());
            ring(p, r, 0, kBlack, kBlack);
            return;
        case PE_IndicatorArrowUp: draw_triangle(p, r, Qt::UpArrow, QColor(enabled ? kBlack : kDark)); return;
        case PE_IndicatorArrowDown: draw_triangle(p, r, Qt::DownArrow, QColor(enabled ? kBlack : kDark)); return;
        case PE_IndicatorArrowLeft: draw_triangle(p, r, Qt::LeftArrow, QColor(enabled ? kBlack : kDark)); return;
        case PE_IndicatorArrowRight: draw_triangle(p, r, Qt::RightArrow, QColor(enabled ? kBlack : kDark)); return;
        default: QProxyStyle::drawPrimitive(element, option, p, widget);
    }
}

void IrixStyle::drawControl(ControlElement element, const QStyleOption* option, QPainter* p, const QWidget* widget) const {
    const QRect& r = option->rect;
    switch (element) {
        case CE_MenuBarEmptyArea: {
            p->fillRect(r, QColor(kFace));
            ring(p, r, 0, kLight, kDark);
            p->fillRect(r.left() + 1, r.top() + 1, r.width() - 2, 1, QColor(kLight));
            p->fillRect(r.left() + 1, r.bottom() - 1, r.width() - 2, 1, QColor(kHalfDark));
            return;
        }
        case CE_MenuBarItem: {
            const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option);
            if (!item) break;
            const QRect q = r.adjusted(0, 1, 0, -1);
            p->fillRect(q, QColor(kFace));
            if (item->state & State_Selected) {
                ring(p, q, 0, kLight, kDark);
                ring(p, q, 1, kLight, kHalfDark);
            }
            drawItemText(p, q, Qt::AlignCenter | Qt::TextShowMnemonic | Qt::TextSingleLine, item->palette, item->state & State_Enabled,
                         item->text, QPalette::ButtonText);
            return;
        }
        case CE_MenuItem: {
            const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option);
            if (!item) break;
            if (item->menuItemType == QStyleOptionMenuItem::Separator) {
                p->fillRect(r, QColor(kFace));
                p->fillRect(r.left(), r.top() + 1, r.width(), 1, Qt::black);
                p->fillRect(r.left(), r.top() + 2, r.width(), 1, QColor(kLight));
                return;
            }
            const bool enabled = item->state & State_Enabled, located = enabled && item->state & State_Selected;
            p->fillRect(r, QColor(located ? 0xFFE0E0E0 : kFace));
            if (located) {  // raised, over a black shadow
                p->fillRect(r.left(), r.top(), r.width(), 2, QColor(0xFFF8F8F8));
                p->fillRect(r.left(), r.top(), 2, r.height(), QColor(0xFFF8F8F8));
                p->fillRect(r.left() + 1, r.bottom() - 1, r.width() - 1, 2, Qt::black);
            }
            QRect t = r.adjusted(kMenuMargin, 0, -kMenuMargin, 0);
            if (item->menuHasCheckableItems) {
                if (item->checkType != QStyleOptionMenuItem::NotCheckable) {
                    QStyleOption mark = *item;
                    mark.state = (enabled ? State_Enabled : State_None) | (item->checked ? State_On : State_Off);
                    const QRect at(r.left() + 6, r.top(), 20, r.height());
                    if (item->checkType == QStyleOptionMenuItem::Exclusive) draw_radio(p, at, &mark);
                    else draw_check(p, at, &mark);
                }
                t.setLeft(t.left() + kMenuMark - 4);
            }
            p->save();
            p->setFont(item->font);
            const QString name = item->text.section('\t', 0, 0), key = item->text.section('\t', 1);
            const int flags = Qt::AlignVCenter | Qt::TextShowMnemonic | Qt::TextSingleLine;
            drawItemText(p, t, flags | Qt::AlignLeft, item->palette, enabled, name, QPalette::ButtonText);
            drawItemText(p, t, flags | Qt::AlignRight, item->palette, enabled, key, QPalette::ButtonText);
            p->restore();
            if (item->menuItemType == QStyleOptionMenuItem::SubMenu)
                draw_triangle(p, QRect(r.right() - 16, r.center().y() - 4, 9, 9), Qt::RightArrow, QColor(enabled ? kBlack : kDark));
            return;
        }
        case CE_MenuEmptyArea: p->fillRect(r, QColor(kFace)); return;
        case CE_TabBarTabShape:
            if (const auto* tab = qstyleoption_cast<const QStyleOptionTab*>(option);
                tab && tab->shape != QTabBar::RoundedWest && tab->shape != QTabBar::RoundedEast) {
                draw_tab(p, tab);
                return;
            }
            break;
        default: break;
    }
    QProxyStyle::drawControl(element, option, p, widget);
}

void IrixStyle::drawComplexControl(ComplexControl control, const QStyleOptionComplex* option, QPainter* p, const QWidget* widget) const {
    if (control == CC_ComboBox) {
        const auto* box = qstyleoption_cast<const QStyleOptionComboBox*>(option);
        if (box && !box->editable) {
            const bool enabled = box->state & State_Enabled;
            draw_raised(p, box->rect, box->state & State_On, enabled && box->state & State_MouseOver, enabled);
            draw_triangle(p, QRect(box->rect.right() - 20, box->rect.center().y() - 5, 11, 11), Qt::DownArrow, QColor(enabled ? kBlack : kDark));
            if (box->state & State_HasFocus) {
                QStyleOption focus = *box;
                focus.rect = box->rect.adjusted(4, 4, -4, -4);
                proxy()->drawPrimitive(PE_FrameFocusRect, &focus, p, widget);
            }
            return;
        }
    } else if (control == CC_ScrollBar) {
        if (const auto* bar = qstyleoption_cast<const QStyleOptionSlider*>(option)) {
            const bool level = bar->orientation == Qt::Horizontal, usable = bar->state & State_Enabled && bar->maximum > bar->minimum;
            auto part = [&](SubControl c) { return proxy()->subControlRect(CC_ScrollBar, bar, c, widget); };
            auto pressed = [&](SubControl c) { return bar->state & State_Sunken && bar->activeSubControls & c; };
            p->fillRect(bar->rect, QColor(kTrough));
            ring(p, bar->rect, 0, kDark, 0xFFE0E0E0);
            draw_scroll_button(p, part(SC_ScrollBarSubLine), level ? Qt::LeftArrow : Qt::UpArrow, usable && bar->sliderValue > bar->minimum,
                               pressed(SC_ScrollBarSubLine));
            draw_scroll_button(p, part(SC_ScrollBarAddLine), level ? Qt::RightArrow : Qt::DownArrow, usable && bar->sliderValue < bar->maximum,
                               pressed(SC_ScrollBarAddLine));
            if (!usable) return;
            const QRect s = part(SC_ScrollBarSlider);
            draw_raised(p, s, false, bar->state & State_MouseOver && bar->activeSubControls & SC_ScrollBarSlider, true);
            for (int i = -1; i <= 1; ++i) {  // something to grip
                const QPoint c = s.center() + (level ? QPoint(i * 4, 0) : QPoint(0, i * 4));
                const QRect dark = level ? QRect(c.x(), s.top() + 5, 1, s.height() - 10) : QRect(s.left() + 5, c.y(), s.width() - 10, 1);
                p->fillRect(dark, QColor(kDarkest));
                p->fillRect(dark.translated(level ? 1 : 0, level ? 0 : 1), QColor(kLight));
            }
            return;
        }
    }
    QProxyStyle::drawComplexControl(control, option, p, widget);
}

}  // namespace sg::app
