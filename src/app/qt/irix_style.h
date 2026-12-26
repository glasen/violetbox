// SPDX-License-Identifier: GPL-2.0-or-later
// Draws the Qt window as IRIX's desktop drew its own ("Indigo Magic"): SGI's
// softer version of Motif. The colours are those on an IRIX 6.5 screen.
#pragma once

#include <QColor>
#include <QProxyStyle>

class QApplication;

namespace sg::app {

namespace irix {

inline constexpr QRgb kFace = 0xFFD8D8D8, kLight = 0xFFF4F4F4, kHalfDark = 0xFFB7B7B7, kDark = 0xFF909090, kDarkest = 0xFF5E5E5E;
inline constexpr QRgb kLocated = 0xFFE8E8E8;  // under the pointer
inline constexpr QRgb kField = 0xFFD4B4B4;    // text to edit
inline constexpr QRgb kTrough = 0xFFBDBDBD, kBackTab = 0xFFC6C6C6, kShadow = 0xFF9D9D9D;
inline constexpr QRgb kSelected = 0xFF86B0C9, kTick = 0xFFD01010;

QFont font(int pixels, bool bold, bool italic);

}  // namespace irix

class IrixStyle : public QProxyStyle {
    Q_OBJECT

public:
    IrixStyle();
    static void apply(QApplication& app);  // the style with its fonts and colours

    using QProxyStyle::polish;
    void polish(QWidget* widget) override;
    QPalette standardPalette() const override;
    int styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget, QStyleHintReturn* data) const override;
    int pixelMetric(PixelMetric metric, const QStyleOption* option, const QWidget* widget) const override;
    QRect subElementRect(SubElement element, const QStyleOption* option, const QWidget* widget) const override;
    QRect subControlRect(ComplexControl control, const QStyleOptionComplex* option, SubControl part, const QWidget* widget) const override;
    QSize sizeFromContents(ContentsType type, const QStyleOption* option, const QSize& size, const QWidget* widget) const override;
    void drawPrimitive(PrimitiveElement element, const QStyleOption* option, QPainter* p, const QWidget* widget) const override;
    void drawControl(ControlElement element, const QStyleOption* option, QPainter* p, const QWidget* widget) const override;
    void drawComplexControl(ComplexControl control, const QStyleOptionComplex* option, QPainter* p, const QWidget* widget) const override;
};

}  // namespace sg::app
