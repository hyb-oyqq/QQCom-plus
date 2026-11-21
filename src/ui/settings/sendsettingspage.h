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
    void capture() override { m_snapshot.capture(); }
    void revert() override { m_snapshot.revert(); }
    void restoreDefaults() override;

private:
    SettingsContext m_context;
    ToggleSnapshot m_snapshot;
};

#endif
