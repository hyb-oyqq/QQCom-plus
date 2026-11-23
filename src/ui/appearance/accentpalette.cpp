#include "ui/appearance/accentpalette.h"

#include "ui/appearance/appearancesettings.h"

#include <algorithm>

#include <cmath>

namespace Appearance {

namespace {

QColor hex(const char *name)
{
    return QColor(QLatin1String(name));
}

// 逐通道线性插值（sRGB 空间，四舍五入）：t=0 得 a，t=1 得 b。
QColor mix(const QColor &a, const QColor &b, double t)
{
    const auto channel = [t](int from, int to) {
        return static_cast<int>(std::lround(from + (to - from) * t));
    };
    return QColor(channel(a.red(), b.red()), channel(a.green(), b.green()), channel(a.blue(), b.blue()));
}

// sRGB 通道线性化（WCAG 2 的 0.03928 阈值）。
double linearChannel(int value)
{
    const double c = value / 255.0;
    return c <= 0.03928 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

double relativeLuminance(const QColor &color)
{
    return 0.2126 * linearChannel(color.red()) + 0.7152 * linearChannel(color.green())
        + 0.0722 * linearChannel(color.blue());
}

// 浅色表原有的字面值：workbench.qss 里 #1d4ed8 主色家族的每一项。
AccentPalette legacyLight()
{
    AccentPalette p;
    p.accent = hex("#1d4ed8");                // workbench.qss:100
    p.border = hex("#1a45c0");                // :100
    p.hover = hex("#163fb3");                 // :101
    p.pressed = hex("#102a6b");               // :103
    p.pressedBorder = hex("#0b1d4d");         // :103
    p.checkedPressed = hex("#12369c");        // :82（扩展开关展开态按下）
    p.disabled = hex("#b7c5e6");              // :104
    p.disabledBorder = hex("#a8b8dd");        // :104
    p.onAccent = hex("#ffffff");              // :100
    p.onAccentDisabled = hex("#f0f3fa");      // :104
    p.selection = hex("#1d4ed8");             // :132
    p.selectionText = hex("#ffffff");         // :132
    p.itemSelected = hex("#d3e0fa");          // :232
    p.itemSelectedText = hex("#14326f");      // :232
    p.focusBorder = hex("#1d4ed8");           // :137
    p.tabText = hex("#1d4ed8");               // :311
    p.tabUnderline = hex("#1d4ed8");          // :314
    p.checkDisabled = hex("#9fb1da");         // :161
    p.checkDisabledBorder = hex("#8fa2cf");   // :161
    p.ink = hex("#1d4ed8");                   // tintedicon.h:65
    p.checkIcon = QStringLiteral(":/icons/check-white.svg");
    return p;
}

// 深色表原有的字面值：workbench-dark.qss。
AccentPalette legacyDark()
{
    AccentPalette p;
    p.accent = hex("#1d4ed8");                // workbench-dark.qss:82
    p.border = hex("#1a45c0");                // :82
    p.hover = hex("#2860e8");                 // :83
    p.pressed = hex("#102a6b");               // :85
    p.pressedBorder = hex("#0b1d4d");         // :85
    p.checkedPressed = hex("#1a45c0");        // :70（扩展开关展开态按下，与 border 同值）
    p.disabled = hex("#3d4a6b");              // :86
    p.disabledBorder = hex("#2d3952");        // :86
    p.onAccent = hex("#ffffff");              // :82
    p.onAccentDisabled = hex("#5a6885");      // :86
    p.selection = hex("#1d4ed8");             // :118
    p.selectionText = hex("#ffffff");         // :118
    p.itemSelected = hex("#1d4ed8");          // :111
    p.itemSelectedText = hex("#ffffff");      // :111
    p.focusBorder = hex("#5b9eff");           // :122
    p.tabText = hex("#8eb6ff");               // :250
    p.tabUnderline = hex("#5b9eff");          // :253
    p.checkDisabled = hex("#3d4a6b");         // :143
    p.checkDisabledBorder = hex("#4a5878");   // :143
    p.ink = hex("#8eb6ff");                   // tintedicon.h:65
    p.checkIcon = QStringLiteral(":/icons/check-white.svg");
    return p;
}

// 着色的文字、边框、图标直接落在面板底上：对比度不足 3.0 时，每次向 toward（浅色表取黑、
// 深色表取白）靠 10%，最多 10 步。默认主色走字面值，不经过这里。
QColor legibleOn(QColor color, const QColor &panel, const QColor &toward)
{
    for (int step = 0; step < 10 && contrastRatio(color, panel) < 3.0; ++step)
        color = mix(color, toward, 0.10);
    return color;
}

} // namespace

double contrastRatio(const QColor &a, const QColor &b)
{
    const double la = relativeLuminance(a);
    const double lb = relativeLuminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

AccentPalette accentPalette(const QColor &accent, bool dark)
{
    if (accent.rgb() == defaultAccent().rgb())
        return dark ? legacyDark() : legacyLight();

    const QColor white(Qt::white);
    const QColor black(Qt::black);
    const QColor darkSurface = hex("#242936"); // 深色表的面板底，禁用色向它靠拢
    const QColor opaque = QColor(accent.rgb());

    AccentPalette p;
    p.accent = opaque;
    p.border = mix(opaque, black, 0.10);
    p.pressed = mix(opaque, black, 0.45);
    p.pressedBorder = mix(opaque, black, 0.60);

    // 主色上的字与勾：白字对比度够就用白，否则用深色。
    const bool whiteInk = contrastRatio(white, opaque) >= 3.0;
    p.onAccent = whiteInk ? white : hex("#111827");
    p.selection = opaque;
    p.selectionText = p.onAccent;
    p.checkIcon = whiteInk ? QStringLiteral(":/icons/check-white.svg")
                           : QStringLiteral(":/icons/check-dark.svg");

    if (dark) {
        p.hover = mix(opaque, white, 0.15);
        p.checkedPressed = p.border;
        p.disabled = mix(opaque, darkSurface, 0.65);
        p.disabledBorder = mix(opaque, darkSurface, 0.55);
        p.onAccentDisabled = hex("#5a6885");
        p.itemSelected = opaque;
        p.itemSelectedText = p.onAccent;
        p.focusBorder = legibleOn(mix(opaque, white, 0.35), darkSurface, white);
        p.tabText = legibleOn(mix(opaque, white, 0.50), darkSurface, white);
        p.tabUnderline = p.focusBorder;
        p.checkDisabled = p.disabled;
        p.checkDisabledBorder = mix(opaque, darkSurface, 0.45);
        p.ink = p.tabText;
    } else {
        p.hover = mix(opaque, black, 0.20);
        p.checkedPressed = mix(opaque, black, 0.30);
        p.disabled = mix(opaque, white, 0.65);
        p.disabledBorder = mix(opaque, white, 0.55);
        p.onAccentDisabled = hex("#f0f3fa");
        p.itemSelected = mix(opaque, white, 0.82);
        p.itemSelectedText = mix(opaque, black, 0.55);
        p.focusBorder = legibleOn(opaque, white, black);
        p.tabText = p.focusBorder;
        p.tabUnderline = p.focusBorder;
        p.checkDisabled = p.disabled;
        p.checkDisabledBorder = p.disabledBorder;
        p.ink = p.focusBorder;
    }
    // 深色字的主色按钮：禁用字取深色字与禁用底之间偏深的一点，保证比固定的浅灰字更清楚。
    if (!whiteInk)
        p.onAccentDisabled = mix(p.onAccent, p.disabled, 0.45);
    return p;
}

} // namespace Appearance
