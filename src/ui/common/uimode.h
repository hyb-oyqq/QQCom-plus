#ifndef UIMODE_H
#define UIMODE_H

class PreferencesStore;

// 精简 / 专家界面模式的偏好键与首次默认判定。
// 精简模式在界面和文档里叫「普通模式」；代码与注释里的「精简」「simple」指的是同一个模式。
namespace UiMode {

inline constexpr char ExpertModeKey[] = "window/expertMode";
// 切到精简时替用户收起了展开着的扩展区，回专家时要再展开（见 MainWindow::followModeWithExtension）。
// 只在为真时存在；用户自己点过「扩展」或已经回到专家后删掉。
inline constexpr char ExtensionCollapsedKey[] = "window/extensionCollapsedBySimple";

// 窗口启动时判定一次当前模式。已存过键就沿用；没有键时，配置里已有任何内容
// （老用户，含从旧版迁移来的配置）视为专家，完全空的新配置视为精简，
// 并把结果立即写入键，之后不再按内容推断。
// 必须在窗口自己往偏好里写任何键之前调用，否则空配置会被窗口自己的写入污染成"有内容"。
bool initialExpertMode(PreferencesStore *store);

}

#endif
