#ifndef APPTHEME_H
#define APPTHEME_H

#include "ui/appearance/accentpalette.h"
#include "ui/appearance/appearancesettings.h"

#include <QColor>
#include <QObject>
#include <QString>
#include <Qt>

class QApplication;

// 浅色 / 深色。工作台样式把底色和字色写死了，写死的值盖住调色板，所以必须换整份 qss。
// Qt 6.5 起 Fusion 会读 QStyleHints::colorScheme()。手动选亮色或暗色时把这个值钉住，
// 选「跟随系统」时放开，系统切换会重刷调色板并换回对应的那份样式表。
// 弹窗不再单独写一套浅色字：它们吃当前这份应用级样式表。
// 画进 QTextDocument 的字色样式表管不到，那些调用点读 isDark() 现取。
// 主色与背景图的外观设置也走这里：两份 qss 是带 @token@ 的模板，按当前明暗、主色和
// 「是否显示背景图」填好后整份套用。默认主色、没有背景图时，填出的文本与引入外观设置
// 之前的 qss 原文逐字相同（tests/ui/fixtures 钉着）。
class AppTheme : public QObject
{
    Q_OBJECT
public:
    enum class Mode { System, Light, Dark };

    static AppTheme *instance();
    static bool isDark();
    static Mode mode();

    // 按当前选择加载样式表。跟随系统时，系统切换会重载。只在程序入口调一次。
    static void install(QApplication *app);
    // 亮色、暗色或跟随系统。外观菜单和启动时恢复的偏好都走这里。
    static void setMode(Mode mode);
    static Mode modeFromKey(const QString &key);
    static QString modeKey(Mode mode);

    // 当前外观设置与「背景图是否真的在显示」（文件存在才算）。没有背景图时放置方式、
    // 不透明度等一律不影响样式表。尚未套用样式表（入口没跑 install / setMode）时只记录，
    // 套用时再生效。主色变化发 accentChanged；样式表文本没变就不重设。
    static void setAppearance(const Appearance::Settings &settings, bool backgroundShown);
    static const Appearance::Settings &appearance();
    static bool backgroundShown();

    // 当前明暗下按主色派生的整套配色，以及代码侧取色（QSS 染不到栅格图标、自绘线条）。
    static Appearance::AccentPalette accentPalette();
    static QColor accent();
    static QColor onAccent();
    static QColor accentInk();
    // 窗口底、面板底、数据区底（当前明暗下的不透明值）。
    static QColor windowColor();
    static QColor panelColor();
    static QColor dataColor();

    // 把样式表模板按指定明暗/外观填好，不套用。defaultStyleSheet 即默认外观、无背景图。
    static QString styleSheet(bool dark, const Appearance::Settings &settings, bool backgroundShown);
    static QString defaultStyleSheet(bool dark);

signals:
    void schemeChanged();
    // 实际主色变了（图标、自绘线等要重染）。明暗切换走 schemeChanged，这里不重复发。
    void accentChanged();

private:
    explicit AppTheme(QObject *parent = nullptr);
    void applyResolved();
    void applyStyleSheet();

    Mode m_mode = Mode::System;
    Appearance::Settings m_appearance;
    bool m_backgroundShown = false;
    bool m_dark = false;
    bool m_installed = false;
    bool m_hasApplied = false;
    bool m_applying = false;
};

#endif
