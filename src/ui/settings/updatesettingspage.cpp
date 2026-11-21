#include "updatesettingspage.h"
#include "persistence/preferencesstore.h"
#include "update/updateroute.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSignalBlocker>

UpdateSettingsPage::UpdateSettingsPage(PreferencesStore *preferences, const QString &currentVersion,
    bool updatesAvailable, QWidget *parent)
    : SettingsPage(parent), m_preferences(preferences), m_updatesAvailable(updatesAvailable)
{
    setObjectName(QStringLiteral("settingsPageUpdate"));
    auto *layout = settingsPageLayout(this);

    // 版本与立即检查
    auto *versionRow = new QHBoxLayout;
    versionRow->addWidget(new QLabel(tr("当前版本"), this));
    auto *version = new QLabel(currentVersion, this);
    version->setObjectName(QStringLiteral("settingsCurrentVersion"));
    versionRow->addWidget(version);
    versionRow->addStretch(1);
    m_checkNow = new QPushButton(tr("立即检查"), this);
    m_checkNow->setObjectName(QStringLiteral("settingsCheckNow"));
    m_checkNow->setAutoDefault(false);
    versionRow->addWidget(m_checkNow);
    layout->addLayout(versionRow);
    m_lastCheck = new QLabel(this);
    m_lastCheck->setObjectName(QStringLiteral("settingsLastCheck"));
    layout->addWidget(m_lastCheck);

    m_autoCheck = new QCheckBox(tr("启动时自动检查更新"), this);
    m_autoCheck->setObjectName(QStringLiteral("settingsAutoCheck"));
    layout->addWidget(m_autoCheck);

    // 线路
    layout->addWidget(new QLabel(tr("更新线路"), this));
    const auto radio = [this, layout](const QString &text, const QString &name) {
        auto *button = new QRadioButton(text, this);
        button->setObjectName(name);
        layout->addWidget(button);
        return button;
    };
    m_routeAuto = radio(tr("自动：先连 GitHub，连不上换镜像"), QStringLiteral("settingsRouteAuto"));
    m_routeMirror = radio(tr("总是用镜像"), QStringLiteral("settingsRouteMirror"));
    m_routeDirect = radio(tr("只连 GitHub"), QStringLiteral("settingsRouteDirect"));

    // 镜像：预置 + 自定义
    auto *mirrorRow = new QHBoxLayout;
    mirrorRow->addWidget(new QLabel(tr("镜像"), this));
    m_mirror = new QComboBox(this);
    m_mirror->setObjectName(QStringLiteral("settingsMirror"));
    for (const auto &preset : builtinMirrors()) m_mirror->addItem(preset.label, preset.prefix);
    m_mirror->addItem(tr("自定义"), QString());
    mirrorRow->addWidget(m_mirror);
    m_custom = new QLineEdit(this);
    m_custom->setObjectName(QStringLiteral("settingsMirrorCustom"));
    m_custom->setPlaceholderText(QStringLiteral("https://"));
    mirrorRow->addWidget(m_custom, 1);
    m_test = new QPushButton(tr("测试"), this);
    m_test->setObjectName(QStringLiteral("settingsTestMirror"));
    m_test->setAutoDefault(false);
    mirrorRow->addWidget(m_test);
    layout->addLayout(mirrorRow);

    m_error = new QLabel(tr("请填写 https:// 开头的镜像地址"), this);
    m_error->setObjectName(QStringLiteral("settingsMirrorError"));
    m_error->setStyleSheet(QStringLiteral("color: #d64545;"));
    layout->addWidget(m_error);
    m_result = new QLabel(this);
    m_result->setObjectName(QStringLiteral("settingsMirrorResult"));
    m_result->setWordWrap(true);
    layout->addWidget(m_result);

    auto *note = new QLabel(
        tr("镜像会代为转发 GitHub 上的更新信息和安装包。下载后仍核对大小和 SHA-256；"
           "但更新信息也来自镜像时，镜像能同时换掉安装包和校验值。「自动」只在拿不到 GitHub 的更新信息时才用镜像。"),
        this);
    note->setObjectName(QStringLiteral("settingsMirrorNote"));
    note->setWordWrap(true);
    layout->addWidget(note);
    layout->addStretch(1);

    connect(m_checkNow, &QPushButton::clicked, this, [this] {
        // 按页面上看着的线路和镜像查这一次，与「测试」一样不等「确定」，也不写偏好。
        // 一次检查最长十几秒：先显示正在检查，结果到了 refreshLastCheck() 再换掉。
        m_lastCheck->setText(tr("正在检查…"));
        emit checkNowRequested(selectedRouteKey(), currentPrefix());
    });
    connect(m_test, &QPushButton::clicked, this, [this] {
        m_result->setText(tr("正在测试…"));
        emit mirrorProbeRequested(currentPrefix());
    });
    connect(m_mirror, &QComboBox::currentIndexChanged, this, &UpdateSettingsPage::onMirrorChoiceChanged);
    connect(m_custom, &QLineEdit::textChanged, this, &UpdateSettingsPage::onMirrorChoiceChanged);
    for (auto *button : {m_routeAuto, m_routeMirror, m_routeDirect})
        connect(button, &QRadioButton::toggled, this, &UpdateSettingsPage::onMirrorChoiceChanged);

    refreshLastCheck();
    refreshMirrorControls();
}

QString UpdateSettingsPage::title() const { return tr("更新"); }

void UpdateSettingsPage::capture()
{
    // 偏好全部暂存到「确定」，这里只把当前存的值摆到控件上。
    const auto read = [this](const char *key, const QVariant &fallback) {
        return m_preferences ? m_preferences->value(QLatin1String(key), fallback) : fallback;
    };
    m_autoCheck->setChecked(read("update/autoCheck", true).toBool());
    switch (updateLineFromKey(read("update/route", QString()).toString())) {
    case UpdateLine::Mirror: m_routeMirror->setChecked(true); break;
    case UpdateLine::Direct: m_routeDirect->setChecked(true); break;
    case UpdateLine::Auto: m_routeAuto->setChecked(true); break;
    }

    // 存的前缀等于某个预置就选它；合格但不是预置则落在「自定义」并填回；
    // 为空或写坏（规范化失败）取第一个预置，免得一打开就因无效自定义地址卡住「确定」。
    const QString stored = read("update/mirror", QString()).toString();
    const QString normalized = normalizeMirrorPrefix(stored);
    int index = 0;
    QString customText;
    if (!normalized.isEmpty()) {
        index = -1;
        for (int i = 0; i < m_mirror->count() - 1; ++i) {
            if (m_mirror->itemData(i).toString() == normalized) index = i;
        }
        if (index < 0) {
            index = m_mirror->count() - 1;
            customText = stored;
        }
    }
    m_custom->setText(customText);
    m_mirror->setCurrentIndex(index);
    m_result->clear();
    refreshMirrorControls();
    // 记下生效值（含默认）：确定时只写改过的键，不把今天的默认值固化进配置。
    m_initialAutoCheck = m_autoCheck->isChecked();
    m_initialRoute = selectedRouteKey();
    // 存了值却规范化失败时，运行时只会直连，界面却显示第一个预置：记成"无"，
    // 「确定」就会把显示的预置写回去，修好坏值，两边一致。
    const bool storedBroken = m_preferences && m_preferences->contains(QStringLiteral("update/mirror"))
                              && normalized.isEmpty();
    m_initialPrefix = storedBroken ? QString() : currentPrefix();
}

void UpdateSettingsPage::commit()
{
    if (!m_preferences) return;
    if (m_autoCheck->isChecked() != m_initialAutoCheck)
        m_preferences->setValue(QStringLiteral("update/autoCheck"), m_autoCheck->isChecked());
    const QString route = selectedRouteKey();
    const bool routeChanged = route != m_initialRoute;
    if (routeChanged) m_preferences->setValue(QStringLiteral("update/route"), route);
    // 「只连 GitHub」时镜像不起作用，自定义框里的半截内容不写进去。
    // 改到会用镜像的线路时，用户看着的那个镜像一并记下；其余情况只在镜像本身改了才写。
    const QString prefix = currentPrefix();
    const bool routeUsesMirror = routeChanged && mirrorInUse();
    if (!prefix.isEmpty() && (prefix != m_initialPrefix || routeUsesMirror))
        m_preferences->setValue(QStringLiteral("update/mirror"), prefix);
}

QString UpdateSettingsPage::selectedRouteKey() const
{
    return updateLineKey(m_routeMirror->isChecked() ? UpdateLine::Mirror
            : m_routeDirect->isChecked()            ? UpdateLine::Direct
                                                    : UpdateLine::Auto);
}

void UpdateSettingsPage::restoreDefaults()
{
    m_autoCheck->setChecked(true);
    m_routeAuto->setChecked(true);
    m_custom->clear();
    m_mirror->setCurrentIndex(0);
}

bool UpdateSettingsPage::canCommit() const
{
    return !(mirrorInUse() && customSelected() && currentPrefix().isEmpty());
}

void UpdateSettingsPage::setUpdatesAvailable(bool available)
{
    m_updatesAvailable = available;
    refreshMirrorControls();
}

void UpdateSettingsPage::refreshLastCheck()
{
    const QDateTime at = m_preferences
        ? QDateTime::fromString(
              m_preferences->value(QStringLiteral("update/lastCheckAt")).toString(), Qt::ISODate)
        : QDateTime();
    if (!at.isValid()) {
        m_lastCheck->setText(tr("还没有检查过"));
        return;
    }
    const QString result = m_preferences->value(QStringLiteral("update/lastCheckResult")).toString();
    m_lastCheck->setText(tr("上次检查：%1，%2").arg(at.toString(QStringLiteral("yyyy-MM-dd HH:mm")), result));
}

void UpdateSettingsPage::showMirrorProbeResult(
    const QString &prefix, bool ok, int elapsedMs, const QString &message)
{
    if (prefix != currentPrefix()) return;
    m_result->setText(ok ? tr("可用，%1 秒").arg(elapsedMs / 1000.0, 0, 'f', 1)
                         : tr("不可用：%1").arg(message));
}

bool UpdateSettingsPage::customSelected() const
{
    return m_mirror->currentIndex() == m_mirror->count() - 1;
}

bool UpdateSettingsPage::mirrorInUse() const
{
    return !m_routeDirect->isChecked();
}

QString UpdateSettingsPage::currentPrefix() const
{
    return customSelected() ? normalizeMirrorPrefix(m_custom->text())
                            : m_mirror->currentData().toString();
}

void UpdateSettingsPage::refreshMirrorControls()
{
    const bool inUse = mirrorInUse();
    const bool custom = customSelected();
    const bool invalid = inUse && custom && currentPrefix().isEmpty();
    m_mirror->setEnabled(inUse);
    m_custom->setEnabled(inUse && custom);
    m_error->setVisible(invalid);
    m_test->setEnabled(m_updatesAvailable && inUse && !currentPrefix().isEmpty());
    m_checkNow->setEnabled(m_updatesAvailable);
}

void UpdateSettingsPage::onMirrorChoiceChanged()
{
    // 换了镜像，之前的测试结果就不再说明它，清掉免得误导。
    m_result->clear();
    refreshMirrorControls();
    emit commitAllowedChanged();
}
