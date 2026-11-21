#include "sendsettingspage.h"

#include <QAction>
#include <QCheckBox>

SendSettingsPage::SendSettingsPage(const SettingsContext &context, QWidget *parent)
    : SettingsPage(parent), m_context(context)
{
    setObjectName(QStringLiteral("settingsPageSend"));
    auto *layout = settingsPageLayout(this);
    const auto toggle = [this, layout](const QString &name, QAction *action) {
        auto *box = new QCheckBox(this);
        box->setObjectName(name);
        bindToggle(box, action);
        layout->addWidget(box);
        m_snapshot.add(action);
    };
    toggle(QStringLiteral("settingsClearOnEnter"), context.clearOnEnter);
    toggle(QStringLiteral("settingsCommandWrap"), context.commandWrap);
    layout->addStretch(1);
}

QString SendSettingsPage::title() const { return tr("发送"); }

void SendSettingsPage::restoreDefaults()
{
    // 默认都不勾。「回车清空」置灰时只是勾选被还原，可用状态仍由「回车发送」决定。
    for (auto *action : {m_context.clearOnEnter, m_context.commandWrap})
        if (action) action->setChecked(false);
}
