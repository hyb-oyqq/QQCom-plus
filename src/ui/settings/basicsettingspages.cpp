#include "basicsettingspages.h"
#include "ui/panels/traffic/trafficpanel.h"

#include <QAction>
#include <QCheckBox>
#include <QRadioButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace {

QVBoxLayout *pageLayout(QWidget *page)
{
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(10);
    return layout;
}

} // namespace

// ---- 常规 ----

GeneralSettingsPage::GeneralSettingsPage(const SettingsContext &context, QWidget *parent)
    : SettingsPage(parent), m_context(context)
{
    setObjectName(QStringLiteral("settingsPageGeneral"));
    auto *layout = pageLayout(this);
    auto *stayOnTop = new QCheckBox(tr("窗口置顶"), this);
    stayOnTop->setObjectName(QStringLiteral("settingsStayOnTop"));
    bindToggle(stayOnTop, context.stayOnTop);
    layout->addWidget(stayOnTop);
    layout->addStretch(1);
    m_snapshot.add(context.stayOnTop);
    m_snapshot.capture();
}

QString GeneralSettingsPage::title() const { return tr("常规"); }

void GeneralSettingsPage::restoreDefaults()
{
    if (m_context.stayOnTop) m_context.stayOnTop->setChecked(false);
}

// ---- 外观 ----

AppearanceSettingsPage::AppearanceSettingsPage(const SettingsContext &context, QWidget *parent)
    : SettingsPage(parent), m_context(context)
{
    setObjectName(QStringLiteral("settingsPageAppearance"));
    auto *layout = pageLayout(this);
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
    capture();
    showSelection(m_original);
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
    auto *layout = pageLayout(this);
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
    layout->addStretch(1);
    capture();
}

QString DisplaySettingsPage::title() const { return tr("数据显示"); }

void DisplaySettingsPage::capture()
{
    m_snapshot.capture();
    if (m_traffic) m_events = m_traffic->rememberedEventChoices();
}

void DisplaySettingsPage::revert()
{
    m_snapshot.revert();
    // 十个开关还原后，关前缀期间被预览改动的事件记忆还要放回，
    // 否则下次打开前缀、重启后读到的都是取消掉的那次选择。
    if (m_traffic) m_traffic->setRememberedEventChoices(m_events);
}

void DisplaySettingsPage::restoreDefaults()
{
    // 默认：始终显示 HEX 不勾，其余全勾。按列表顺序设，前缀先开，后面的开关才可用。
    for (auto *action : std::as_const(m_actions))
        action->setChecked(action->objectName() != QLatin1String("alwaysShowHex"));
}
