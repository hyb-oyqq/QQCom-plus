#ifndef APPEARANCESETTINGS_H
#define APPEARANCESETTINGS_H

#include <QColor>
#include <QList>
#include <QString>

class PreferencesStore;

// 外观设置：主色、背景图及面板效果的数据模型与偏好读写。只管"存什么、怎么存"，
// 不碰界面；主色派生出的整套配色在 accentpalette.h。
namespace Appearance {

// 偏好键。取值格式与范围见 load()。
inline constexpr char AccentKey[] = "appearance/accent";
inline constexpr char BackgroundKey[] = "appearance/background";
inline constexpr char PlacementKey[] = "appearance/placement";
inline constexpr char FillKey[] = "appearance/fill";
inline constexpr char EffectKey[] = "appearance/effect";
inline constexpr char PanelOpacityKey[] = "appearance/panelOpacity";
inline constexpr char BlurKey[] = "appearance/blur";
inline constexpr char DataMaskKey[] = "appearance/dataMask";
inline constexpr char FrostedOpacityKey[] = "appearance/frostedOpacity";
inline constexpr char GlassBrightnessKey[] = "appearance/glassBrightness";
inline constexpr char GlassSaturationKey[] = "appearance/glassSaturation";

// 数值范围与默认值（面板不透明度 / 模糊强度 / 数据区遮罩）。
inline constexpr int PanelOpacityMin = 20;
inline constexpr int PanelOpacityMax = 100;
inline constexpr int PanelOpacityDefault = 55;
inline constexpr int BlurMin = 2;
inline constexpr int BlurMax = 40;
inline constexpr int BlurDefault = 12;
inline constexpr int DataMaskMin = 0;
inline constexpr int DataMaskMax = 95;
inline constexpr int DataMaskDefault = 65;
// 毛玻璃自己的面板不透明度（半透明仍用 panelOpacity），以及玻璃（模糊图）的亮度与饱和度。
inline constexpr int FrostedOpacityMin = 20;
inline constexpr int FrostedOpacityMax = 100;
inline constexpr int FrostedOpacityDefault = 40;
inline constexpr int GlassBrightnessMin = -50;
inline constexpr int GlassBrightnessMax = 50;
inline constexpr int GlassBrightnessDefault = 0;
inline constexpr int GlassSaturationMin = 0;
inline constexpr int GlassSaturationMax = 200;
inline constexpr int GlassSaturationDefault = 100;

// 背景图铺在哪里 / 怎么填充 / 面板用什么效果盖在图上。
enum class Placement { Window, DataArea, PortBar };
enum class Fill { Cover, Contain, Stretch, Tile, Center };
enum class Effect { Translucent, Frosted };

struct Preset {
    QString name;
    QColor color;
};

// 固定的主色预设，顺序即界面显示顺序；首项是默认色。
QList<Preset> presets();
// 默认主色（默认蓝 #1d4ed8）。主色为它时，界面与引入外观设置之前逐字一致。
QColor defaultAccent();

struct Settings {
    QColor accent = defaultAccent();
    // 复制后的背景图绝对路径；空表示不用背景图。
    QString background;
    Placement placement = Placement::Window;
    Fill fill = Fill::Cover;
    Effect effect = Effect::Translucent;
    int panelOpacity = PanelOpacityDefault;
    int blur = BlurDefault;
    int dataMask = DataMaskDefault;
    int frostedOpacity = FrostedOpacityDefault;
    int glassBrightness = GlassBrightnessDefault;
    int glassSaturation = GlassSaturationDefault;

    // 主色只比较 rgb()，忽略 alpha；其余字段逐项比较。
    bool operator==(const Settings &other) const;
    bool operator!=(const Settings &other) const { return !(*this == other); }
};

// 枚举与偏好字符串互转；未知字符串回到默认值（window / cover / translucent）。
QString placementKey(Placement placement);
Placement placementFromKey(const QString &key);
QString fillKey(Fill fill);
Fill fillFromKey(const QString &key);
QString effectKey(Effect effect);
Effect effectFromKey(const QString &key);

// 缺键或非法值取默认，整数越界夹到范围内。prefs 为空时返回默认设置。
Settings load(PreferencesStore *prefs);
// 写全部键；background 为空时删键。includeBackground 为假时不碰 appearance/background（图没换时
// 不能拿手里的旧路径覆盖别处写下的新路径）。只写入，不 sync，由调用方决定何时落盘。
void save(PreferencesStore *prefs, const Settings &settings, bool includeBackground = true);

} // namespace Appearance

#endif
