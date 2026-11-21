#include "basicsettingspages.h"
#include "ui/panels/traffic/trafficpanel.h"

#include <QAction>
#include <QCheckBox>
#include <QRadioButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

// ---- 常规 ----

GeneralSettingsPage::GeneralSettingsPage(const SettingsContext &context, QWidget *parent)
    : SettingsPage(parent), m_context(context)
{
    setObjectName(QStringLiteral("settingsPageGeneral"));
    auto *layout = settingsPageLayout(this);
    auto *stayOnTop = new QCheckBox(tr("窗口置顶"), this);
    stayOnTop->setObjectName(QStringLiteral("settingsStayOnTop"));
    bindToggle(stayOnTop, context.stayOnTop);
    layout->addWidget(stayOnTop);
    m_expert = new QCheckBox(tr("专家模式"), this);
    m_expert->setObjectName(QStringLiteral("settingsExpertMode"));
    m_expert->setToolTip(tr("打开：全功能界面；关闭：精简界面"));
    m_expert->setEnabled(bool(context.expertMode));
    showExpert(context.expertMode ? context.expertMode() : true);
    layout->addWidget(m_expert);
    layout->addStretch(1);
    m_snapshot.add(context.stayOnTop);
}

QString GeneralSettingsPage::title() const { return tr("常规"); }

void GeneralSettingsPage::showExpert(bool expert)
{
    const QSignalBlocker blocker(m_expert);
    m_expert->setChecked(expert);
}

void GeneralSettingsPage::capture()
{
    m_snapshot.capture();
    showExpert(m_context.expertMode ? m_context.expertMode() : true);
}

void GeneralSettingsPage::revert()
{
    m_snapshot.revert();
    // 勾选框只是暂存，取消只需放回当前的实际模式，对主窗口没有任何动作。
    showExpert(m_context.expertMode ? m_context.expertMode() : true);
}

bool GeneralSettingsPage::confirmCommit()
{
    // 只有「专家 → 精简」需要问：被拒绝就把勾选放回去，窗口留着让用户重新决定。
    const bool current = m_context.expertMode ? m_context.expertMode() : true;
    if (!current || m_expert->isChecked()) return true;
    if (!m_context.confirmLeaveExpert || m_context.confirmLeaveExpert()) return true;
    showExpert(true);
    return false;
}

void GeneralSettingsPage::commit()
{
    if (!m_context.expertMode || !m_context.setExpertMode) return;
    if (m_expert->isChecked() != m_context.expertMode()) m_context.setExpertMode(m_expert->isChecked());
}

void GeneralSettingsPage::restoreDefaults()
{
    if (m_context.stayOnTop) m_context.stayOnTop->setChecked(false);
}

// ---- 外观 ----

AppearanceSettingsPage::AppearanceSettingsPage(const SettingsContext &context, QWidget *parent)
    : SettingsPage(parent), m_context(context)
{
    setObjectName(QStringLiteral("settingsPageAppearance"));
    auto *layout = settingsPageLayout(this);
    const auto radio = [this, layout](const QString &text, const QString &name, const QString &key) {
        auto *button = new QRadioButton(text, this);
        button->setObjectName(name);
        connect(button, &QRadioButton::toggled, this, [this, key](bool on) {
            if (on) apply(key);
        });
        layout->addWidget(button);
        return button;
    };
    m_light = radio(tr("亮色"), QStringLiteral("settingsSchemeLight"), QStringLiteral("light"));
    m_dark = radio(tr("暗色"), QStringLiteral("settingsSchemeDark"), QStringLiteral("dark"));
    m_system = radio(tr("跟随系统"), QStringLiteral("settingsSchemeSystem"), QStringLiteral("system"));
    layout->addStretch(1);
    // 原值由对话框加页时 capture() 记下；这里只让单选钮先指到当前外观。
    showSelection(m_context.colorScheme ? m_context.colorScheme() : QStringLiteral("system"));
}

QString AppearanceSettingsPage::title() const { return tr("外观"); }

void AppearanceSettingsPage::capture()
{
    m_original = m_context.colorScheme ? m_context.colorScheme() : QStringLiteral("system");
}

void AppearanceSettingsPage::revert()
{
    apply(m_original);
}

void AppearanceSettingsPage::restoreDefaults()
{
    apply(QStringLiteral("system"));
}

void AppearanceSettingsPage::apply(const QString &key)
{
    if (m_context.setColorScheme) m_context.setColorScheme(key);
    showSelection(key);
}

void AppearanceSettingsPage::showSelection(const QString &key)
{
    // 只更新勾选，不触发 toggled：应用已经由调用方做过。
    const QSignalBlocker a(m_light), b(m_dark), c(m_system);
    m_light->setChecked(key == QLatin1String("light"));
    m_dark->setChecked(key == QLatin1String("dark"));
    m_system->setChecked(key == QLatin1String("system"));
}

// ---- 数据显示 ----

DisplaySettingsPage::DisplaySettingsPage(const SettingsContext &context, QWidget *parent)
    : SettingsPage(parent), m_traffic(context.traffic)
{
    setObjectName(QStringLiteral("settingsPageDisplay"));
    auto *layout = settingsPageLayout(this);
    if (context.traffic) {
        const auto a = context.traffic->settingsActions();
        // 「显示前缀」必须第一个：快照还原时它先动，依赖它的开关才会恢复可用。
        m_actions = {a.prefix, a.showAnsi, a.prefixTimestamp, a.prefixLength, a.alwaysShowHex,
            a.autoWrap, a.showInfo, a.showWarning, a.showError, a.showState};
    }
    for (auto *action : std::as_const(m_actions)) {
        auto *box = new QCheckBox(this);
        box->setObjectName(QStringLiteral("settings_") + action->objectName());
        bindToggle(box, action);
        layout->addWidget(box);
        m_snapshot.add(action);
    }
    m_textFormat = addTextFormatRow(layout, this, QStringLiteral("settingsTrafficTextFormat"));
    if (m_traffic) {
        showTextFormat(m_textFormat, m_traffic->textFormat());
        // 改动即时预览：当前显示的是文本编码时画面跟着换，显示 HEX 等格式时只改记忆。
        connect(m_textFormat, &QComboBox::currentIndexChanged, this,
            [this](int) { m_traffic->setTextFormat(textFormatOf(m_textFormat)); });
    } else {
        m_textFormat->setEnabled(false);
    }
    layout->addStretch(1);
}

QString DisplaySettingsPage::title() const { return tr("数据显示"); }

void DisplaySettingsPage::capture()
{
    m_snapshot.capture();
    if (!m_traffic) return;
    m_events = m_traffic->rememberedEventChoices();
    m_originalText = m_traffic->textFormat();
    m_originalDisplay = m_traffic->displayFormat();
}

void DisplaySettingsPage::revert()
{
    m_snapshot.revert();
    if (!m_traffic) return;
    // 十个开关还原后，关前缀期间被预览改动的事件记忆还要放回，
    // 否则下次打开前缀、重启后读到的都是取消掉的那次选择。
    m_traffic->setRememberedEventChoices(m_events);
    // 先还原当前显示格式，再还原文本编码：显示 HEX 时预览只动了文本编码。
    m_traffic->setDisplayFormat(m_originalDisplay);
    m_traffic->setTextFormat(m_originalText);
    showTextFormat(m_textFormat, m_originalText);
}

void DisplaySettingsPage::restoreDefaults()
{
    if (m_traffic) m_textFormat->setCurrentIndex(m_textFormat->findData(
        static_cast<int>(PayloadCodec::Format::Utf8)));
    // 默认：始终显示 HEX 不勾，其余全勾。按列表顺序设，前缀先开，后面的开关才可用。
    for (auto *action : std::as_const(m_actions))
        action->setChecked(action->objectName() != QLatin1String("alwaysShowHex"));
}
