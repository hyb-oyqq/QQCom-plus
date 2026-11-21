#include "sendsettingspage.h"

#include <QAction>
#include <QCheckBox>
#include "ui/panels/sending/sendpanel.h"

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
    m_textFormat = addTextFormatRow(layout, this, QStringLiteral("settingsSendTextFormat"));
    if (context.sender) {
        showTextFormat(m_textFormat, context.sender->textFormat());
        // 改动即时预览：当前发送格式是文本编码时发送区跟着换，发送 HEX 等格式时只改记忆。
        connect(m_textFormat, &QComboBox::currentIndexChanged, this,
            [this](int) { m_context.sender->setTextFormat(textFormatOf(m_textFormat)); });
    } else {
        m_textFormat->setEnabled(false);
    }
    layout->addStretch(1);
}

QString SendSettingsPage::title() const { return tr("发送"); }

void SendSettingsPage::capture()
{
    m_snapshot.capture();
    if (!m_context.sender) return;
    m_originalText = m_context.sender->textFormat();
    m_originalSend = m_context.sender->sendFormat();
}

void SendSettingsPage::revert()
{
    m_snapshot.revert();
    if (!m_context.sender) return;
    // 先还原当前发送格式，再还原文本编码：发送 HEX 时预览只动了文本编码。
    m_context.sender->setSendFormat(m_originalSend);
    m_context.sender->setTextFormat(m_originalText);
    showTextFormat(m_textFormat, m_originalText);
}

void SendSettingsPage::restoreDefaults()
{
    // 默认都不勾。「回车清空」置灰时只是勾选被还原，可用状态仍由「回车发送」决定。
    for (auto *action : {m_context.clearOnEnter, m_context.commandWrap})
        if (action) action->setChecked(false);
    // 文本编码默认 UTF-8。
    if (m_context.sender) m_textFormat->setCurrentIndex(m_textFormat->findData(
        static_cast<int>(PayloadCodec::Format::Utf8)));
}
