#ifndef ACCENTPALETTE_H
#define ACCENTPALETTE_H

#include <QColor>
#include <QString>

namespace Appearance {

// 主色派生的整套配色。样式表模板按这些字段填值，代码取色（accentInk 等）也读它。
// 字段名对应界面用途：
//   accent/border/hover/pressed/pressedBorder/disabled/disabledBorder  蓝色主按钮及其状态
//   checkedPressed                                                    指令面板扩展开关展开态按下时的底色
//   onAccent/onAccentDisabled                                         主色底上的文字（禁用态另算）
//   selection/selectionText                                           输入框文本选区
//   itemSelected/itemSelectedText                                     菜单、列表、表格的选中项
//   focusBorder                                                       焦点与勾选框悬停边框
//   tabText/tabUnderline                                              页签选中态
//   checkDisabled/checkDisabledBorder                                 置灰但勾着的勾选框
//   ink                                                               着色图标
//   checkIcon                                                         勾选框里的勾（深浅两版图标）
struct AccentPalette {
    QColor accent, border, hover, pressed, pressedBorder, disabled, disabledBorder;
    QColor checkedPressed;
    QColor onAccent, onAccentDisabled;
    QColor selection, selectionText;
    QColor itemSelected, itemSelectedText;
    QColor focusBorder;
    QColor tabText, tabUnderline;
    QColor checkDisabled, checkDisabledBorder;
    QColor ink;
    QString checkIcon;
};

// 默认主色按明暗逐项返回两份样式表里原有的字面值；其他主色按明暗各自的规则混合推出。
AccentPalette accentPalette(const QColor &accent, bool dark);
// WCAG 2 对比度：(亮+0.05)/(暗+0.05)，范围 1 到 21。
double contrastRatio(const QColor &a, const QColor &b);

} // namespace Appearance

#endif
