#ifndef BASICSETTINGSPAGES_H
#define BASICSETTINGSPAGES_H

#include "settingspage.h"
#include "settingsdialog.h"
#include "settingstoggles.h"
#include "ui/panels/traffic/filterflags.h"

class QCheckBox;
class QLabel;
class QPushButton;
class QRadioButton;
class QSlider;
class QTimer;
class QAction;

// 常规：窗口置顶（跟状态栏的图钉按钮是同一个状态）和专家模式。
// 置顶即时生效；专家模式有副作用（停功能、换界面），只暂存在勾选框里，确定时才落实。
class GeneralSettingsPage final : public SettingsPage
{
    Q_OBJECT
public:
    explicit GeneralSettingsPage(const SettingsContext &context, QWidget *parent = nullptr);
    QString title() const override;
    void capture() override;
    void revert() override;
    void commit() override;
    // 只恢复窗口置顶；专家模式不是「默认值」问题，恢复默认不碰它。
    void restoreDefaults() override;
    bool confirmCommit() override;

private:
    // 勾选框显示 expert，不当作用户操作。
    void showExpert(bool expert);

    SettingsContext m_context;
    ToggleSnapshot m_snapshot;
    QCheckBox *m_expert = nullptr;
};

// 外观：明暗、主色、背景图与面板效果。点选即预览，取消时回到打开时的外观。
// 明暗沿用旧行为（点选即应用并写偏好，取消时应用回原值）；主色、背景图与面板效果只预览，
// 偏好与图片复制都留到「确定」：confirmCommit 先把图复制进配置目录（失败就留在窗口里提示），
// commit 再写偏好。
class AppearanceSettingsPage final : public SettingsPage
{
    Q_OBJECT
public:
    explicit AppearanceSettingsPage(const SettingsContext &context, QWidget *parent = nullptr);
    QString title() const override;
    void capture() override;
    void revert() override;
    void commit() override;
    void restoreDefaults() override;
    bool confirmCommit() override;

    // 测试钩子（同 GeneralSettingsPage 的做法）：替换系统文件框 / 取色框；传空函数恢复默认。
    // 图片钩子返回所选文件路径，空串表示取消；取色钩子收到当前主色，返回无效颜色表示取消。
    void setImagePicker(std::function<QString()> picker);
    void setColorPicker(std::function<QColor(const QColor &current)> picker);

private:
    void apply(const QString &key);
    void showSelection(const QString &key);
    // 让所有控件显示 m_current（不触发预览）。
    void showSettings();
    void showAccent();
    void showImage();
    void showSliderValues();
    // 「面板不透明度」滑块当前读写的字段：整个窗口 + 毛玻璃是 frostedOpacity，其余是 panelOpacity。
    int &opacityField();
    // 让不透明度滑块显示 opacityField() 的值（不触发预览）。
    void showOpacity();
    void updateEnabled();
    void showError(const QString &text);
    // 预览 m_current；滑块的预览先排队合并。
    void preview();
    void chooseImage();
    void chooseCustomAccent();
    void clearImage();
    void setAccent(const QColor &color);
    // 丢掉确定时（confirmCommit）已复制、尚未提交的那份图。
    void discardImport();

    SettingsContext m_context;
    QString m_original;
    Appearance::Settings m_originalAppearance;
    Appearance::Settings m_current;
    // 确定时已复制好的图（来自 m_importedSource 这张原图）；commit 用它，不再复制第二次。
    QString m_imported;
    QString m_importedSource;
    // 缩略图当前对应的路径，没变就不重读。
    QString m_thumbnailPath;
    // m_current.background 指着的图读不出来（文件丢了、被占用、损坏）。只影响显示：页面按没有图
    // 显示、背景控件置灰，路径照旧留在 m_current 里，没动过这一页就不算改动。
    bool m_imageUnreadable = false;
    std::function<QString()> m_imagePicker;
    std::function<QColor(const QColor &)> m_colorPicker;
    QTimer *m_previewTimer = nullptr;

    QRadioButton *m_light = nullptr;
    QRadioButton *m_dark = nullptr;
    QRadioButton *m_system = nullptr;
    QList<QPushButton *> m_presets;
    QPushButton *m_custom = nullptr;
    QLabel *m_thumbnail = nullptr;
    QLabel *m_imageName = nullptr;
    QLabel *m_imageError = nullptr;
    QPushButton *m_clear = nullptr;
    QComboBox *m_placement = nullptr;
    QComboBox *m_fill = nullptr;
    QRadioButton *m_translucent = nullptr;
    QRadioButton *m_frosted = nullptr;
    QSlider *m_opacity = nullptr;
    QSlider *m_blur = nullptr;
    QSlider *m_brightness = nullptr;
    QSlider *m_saturation = nullptr;
    QSlider *m_mask = nullptr;
    QLabel *m_opacityValue = nullptr;
    QLabel *m_blurValue = nullptr;
    QLabel *m_brightnessValue = nullptr;
    QLabel *m_saturationValue = nullptr;
    QLabel *m_maskValue = nullptr;
    // 随「有图」「铺在哪里」「效果」置灰的整行：标签与控件一起。
    QList<QWidget *> m_placementRow, m_fillRow, m_effectRow, m_opacityRow, m_blurRow, m_maskRow;
};

// 数据显示：数据区里行内容与事件类型的十个开关，就是面板菜单里同一批命令。
class DisplaySettingsPage final : public SettingsPage
{
    Q_OBJECT
public:
    explicit DisplaySettingsPage(const SettingsContext &context, QWidget *parent = nullptr);
    QString title() const override;
    void capture() override;
    void revert() override;
    void restoreDefaults() override;

private:
    // 与快照同一顺序，「显示前缀」最先。
    QList<QAction *> m_actions;
    ToggleSnapshot m_snapshot;
    // 面板里记着的事件选择（关前缀期间的隐藏状态），取消时一并放回。
    TrafficPanel *m_traffic = nullptr;
    FilterFlagsState m_events;
    // 「文本编码」下拉与打开时的文本编码、当前显示格式（下拉不是命令，快照手写）。
    QComboBox *m_textFormat = nullptr;
    PayloadCodec::Format m_originalText = PayloadCodec::Format::Utf8;
    PayloadCodec::Format m_originalDisplay = PayloadCodec::Format::Utf8;
};

#endif
