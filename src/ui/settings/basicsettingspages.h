#ifndef BASICSETTINGSPAGES_H
#define BASICSETTINGSPAGES_H

#include "settingspage.h"
#include "settingsdialog.h"
#include "settingstoggles.h"
#include "ui/panels/traffic/filterflags.h"

class QCheckBox;
class QRadioButton;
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

// 外观：亮色 / 暗色 / 跟随系统。点选即应用，取消时应用回打开时的值。
class AppearanceSettingsPage final : public SettingsPage
{
    Q_OBJECT
public:
    explicit AppearanceSettingsPage(const SettingsContext &context, QWidget *parent = nullptr);
    QString title() const override;
    void capture() override;
    void revert() override;
    void restoreDefaults() override;

private:
    // 应用并让单选钮跟上；单选钮自己的 toggled 不再回头调用，避免重复应用。
    void apply(const QString &key);
    void showSelection(const QString &key);

    SettingsContext m_context;
    QString m_original;
    QRadioButton *m_light = nullptr;
    QRadioButton *m_dark = nullptr;
    QRadioButton *m_system = nullptr;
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
