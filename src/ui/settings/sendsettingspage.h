#ifndef SENDSETTINGSPAGE_H
#define SENDSETTINGSPAGE_H

#include "settingspage.h"
#include "settingsdialog.h"
#include "settingstoggles.h"

// 发送：发送区「回车清空」与快捷指令「换行」，都是面板上同一批命令的另一个门面。
// 「回车清空」是否可用跟随主页的「回车发送」，由命令自己的可用状态决定。
class SendSettingsPage final : public SettingsPage
{
    Q_OBJECT
public:
    explicit SendSettingsPage(const SettingsContext &context, QWidget *parent = nullptr);
    QString title() const override;
    void capture() override;
    void revert() override;
    void restoreDefaults() override;

private:
    SettingsContext m_context;
    ToggleSnapshot m_snapshot;
    // 「文本编码」下拉与打开时的文本编码、当前发送格式（下拉不是命令，快照手写）。
    QComboBox *m_textFormat = nullptr;
    PayloadCodec::Format m_originalText = PayloadCodec::Format::Utf8;
    PayloadCodec::Format m_originalSend = PayloadCodec::Format::Utf8;
};

#endif
