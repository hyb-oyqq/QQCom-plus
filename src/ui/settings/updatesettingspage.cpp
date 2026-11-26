#include "updatesettingspage.h"
#include "persistence/preferencesstore.h"
#include "update/updateroute.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QIntValidator>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSignalBlocker>

namespace {
constexpr int SpeedBaseLabelRole = Qt::UserRole + 1;
constexpr int SpeedTimeoutMs = 5000;

QString seconds(int elapsedMs) { return QString::number(elapsedMs / 1000.0, 'f', 1); }
}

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
    m_routeAuto = radio(tr("自动：自动优选线路"), QStringLiteral("settingsRouteAuto"));
    m_routeMirror = radio(tr("总是用镜像"), QStringLiteral("settingsRouteMirror"));
    m_routeDirect = radio(tr("只连 GitHub"), QStringLiteral("settingsRouteDirect"));

    // 镜像：预置 + 自定义
    auto *mirrorRow = new QHBoxLayout;
    mirrorRow->addWidget(new QLabel(tr("镜像"), this));
    m_mirror = new QComboBox(this);
    m_mirror->setObjectName(QStringLiteral("settingsMirror"));
    for (const auto &preset : builtinMirrors()) m_mirror->addItem(preset.label, preset.prefix);
    m_mirror->addItem(tr("自定义"), QString());
    // 测速会给项文字加后缀，原文记在这里，下一轮和汇总时据此取回。
    for (int i = 0; i < m_mirror->count(); ++i)
        m_mirror->setItemData(i, m_mirror->itemText(i), SpeedBaseLabelRole);
    mirrorRow->addWidget(m_mirror);
    m_custom = new QLineEdit(this);
    m_custom->setObjectName(QStringLiteral("settingsMirrorCustom"));
    m_custom->setPlaceholderText(QStringLiteral("https://"));
    mirrorRow->addWidget(m_custom, 1);
    m_speedTest = new QPushButton(tr("一键测速"), this);
    m_speedTest->setObjectName(QStringLiteral("settingsSpeedTest"));
    m_speedTest->setAutoDefault(false);
    mirrorRow->addWidget(m_speedTest);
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
           "但更新信息也来自镜像时，镜像能同时换掉安装包和校验值。「自动」自动测速优选最快速度的下载线路。"),
        this);
    note->setObjectName(QStringLiteral("settingsMirrorNote"));
    note->setWordWrap(true);
    layout->addWidget(note);

    // 网络代理：只管更新请求。三个单选放在组框里，与上面的线路单选各自互斥。
    auto *proxyBox = new QGroupBox(tr("网络代理"), this);
    proxyBox->setObjectName(QStringLiteral("settingsProxyGroup"));
    auto *proxyLayout = new QVBoxLayout(proxyBox);
    proxyLayout->setContentsMargins(12, 10, 12, 10);
    proxyLayout->setSpacing(8);
    auto *modeRow = new QHBoxLayout;
    modeRow->setSpacing(14);
    const auto proxyRadio = [proxyBox, modeRow](const QString &text, const QString &name) {
        auto *button = new QRadioButton(text, proxyBox);
        button->setObjectName(name);
        modeRow->addWidget(button);
        return button;
    };
    m_proxySystem = proxyRadio(tr("使用系统代理"), QStringLiteral("settingsProxySystem"));
    m_proxyNone = proxyRadio(tr("不使用代理"), QStringLiteral("settingsProxyNone"));
    m_proxyCustom = proxyRadio(tr("自定义代理"), QStringLiteral("settingsProxyCustom"));
    modeRow->addStretch(1);
    proxyLayout->addLayout(modeRow);

    auto *fieldRow = new QHBoxLayout;
    const auto addField = [proxyBox, fieldRow](const QString &text, QWidget *field, int stretch) {
        auto *label = new QLabel(text, proxyBox);
        label->setBuddy(field);
        fieldRow->addWidget(label);
        fieldRow->addWidget(field, stretch);
    };
    m_proxyType = new QComboBox(proxyBox);
    m_proxyType->setObjectName(QStringLiteral("settingsProxyType"));
    m_proxyType->addItem(tr("HTTP"), int(UpdateProxy::Type::Http));
    m_proxyType->addItem(tr("SOCKS5"), int(UpdateProxy::Type::Socks5));
    addField(tr("类型"), m_proxyType, 0);
    m_proxyHost = new QLineEdit(proxyBox);
    m_proxyHost->setObjectName(QStringLiteral("settingsProxyHost"));
    addField(tr("地址"), m_proxyHost, 1);
    // 端口用文本框加整数校验，而不是数值框：没填时就是空的，不会冒出一个默认端口。
    m_proxyPort = new QLineEdit(proxyBox);
    m_proxyPort->setObjectName(QStringLiteral("settingsProxyPort"));
    m_proxyPort->setValidator(new QIntValidator(1, 65535, m_proxyPort));
    m_proxyPort->setMaximumWidth(72);
    addField(tr("端口"), m_proxyPort, 0);
    proxyLayout->addLayout(fieldRow);

    m_proxyError = new QLabel(tr("请填写代理地址和端口"), proxyBox);
    m_proxyError->setObjectName(QStringLiteral("settingsProxyError"));
    m_proxyError->setStyleSheet(QStringLiteral("color: #d64545;"));
    proxyLayout->addWidget(m_proxyError);
    auto *proxyNote = new QLabel(tr("代理只用于检查和下载更新。"), proxyBox);
    proxyNote->setObjectName(QStringLiteral("settingsProxyNote"));
    proxyNote->setWordWrap(true);
    proxyLayout->addWidget(proxyNote);
    layout->addWidget(proxyBox);
    layout->addStretch(1);

    connect(m_checkNow, &QPushButton::clicked, this, [this] {
        // 按页面上看着的线路、镜像和代理查这一次，与「一键测速」一样不等「确定」，也不写偏好。
        // 一次检查最长十几秒：先显示正在检查，结果到了 refreshLastCheck() 再换掉。
        m_lastCheck->setText(tr("正在检查…"));
        emit checkNowRequested(selectedRouteKey(), currentPrefix(), stagedProxy());
    });
    connect(m_speedTest, &QPushButton::clicked, this, &UpdateSettingsPage::startSpeedTest);
    connect(m_mirror, &QComboBox::currentIndexChanged, this, &UpdateSettingsPage::onMirrorChoiceChanged);
    connect(m_custom, &QLineEdit::textChanged, this, &UpdateSettingsPage::onMirrorChoiceChanged);
    for (auto *button : {m_routeAuto, m_routeMirror, m_routeDirect})
        connect(button, &QRadioButton::toggled, this, &UpdateSettingsPage::onMirrorChoiceChanged);
    for (auto *button : {m_proxySystem, m_proxyNone, m_proxyCustom})
        connect(button, &QRadioButton::toggled, this, &UpdateSettingsPage::onProxyChanged);
    connect(m_proxyType, &QComboBox::currentIndexChanged, this, &UpdateSettingsPage::onProxyChanged);
    connect(m_proxyHost, &QLineEdit::textChanged, this, &UpdateSettingsPage::onProxyChanged);
    connect(m_proxyPort, &QLineEdit::textChanged, this, &UpdateSettingsPage::onProxyChanged);

    refreshLastCheck();
    refreshControls();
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
    // 代理按存的值摆上去；手改坏的值按默认（见 readUpdateProxy）。
    showProxy(readUpdateProxy([this](const QString &key) {
        return m_preferences ? m_preferences->value(key) : QVariant();
    }));
    refreshControls();
    // 记下生效值（含默认）：确定时只写改过的键，不把今天的默认值固化进配置。
    m_initialAutoCheck = m_autoCheck->isChecked();
    m_initialRoute = selectedRouteKey();
    // 存了值却规范化失败时，运行时只会直连，界面却显示第一个预置：记成"无"，
    // 「确定」就会把显示的预置写回去，修好坏值，两边一致。
    const bool storedBroken = m_preferences && m_preferences->contains(QStringLiteral("update/mirror"))
                              && normalized.isEmpty();
    m_initialPrefix = storedBroken ? QString() : currentPrefix();
    m_initialProxy = stagedProxy();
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
    // 代理的四个键一起写，没改就一个都不写。
    const UpdateProxy proxy = stagedProxy();
    if (proxy != m_initialProxy) {
        writeUpdateProxy(proxy, [this](const QString &key, const QVariant &value) {
            m_preferences->setValue(key, value);
        });
    }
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
    showProxy(UpdateProxy());
}

bool UpdateSettingsPage::canCommit() const
{
    return !(mirrorInUse() && customSelected() && currentPrefix().isEmpty()) && stagedProxy().isComplete();
}

void UpdateSettingsPage::setUpdatesAvailable(bool available)
{
    m_updatesAvailable = available;
    refreshControls();
}

namespace {

// 只有自定义代理才看类型、地址和端口：别的模式下这三项只是留着的填写内容，不影响请求。
bool sameEffectiveProxy(const UpdateProxy &a, const UpdateProxy &b)
{
    if (a.mode != b.mode) return false;
    return a.mode != UpdateProxy::Mode::Custom || (a.type == b.type && a.host == b.host && a.port == b.port);
}

} // namespace

UpdateProxy UpdateSettingsPage::stagedProxy() const
{
    UpdateProxy proxy;
    proxy.mode = m_proxyCustom->isChecked() ? UpdateProxy::Mode::Custom
                 : m_proxyNone->isChecked() ? UpdateProxy::Mode::None
                                            : UpdateProxy::Mode::System;
    proxy.type = UpdateProxy::Type(m_proxyType->currentData().toInt());
    proxy.host = m_proxyHost->text().trimmed();
    bool ok = false;
    const int port = m_proxyPort->text().toInt(&ok);
    proxy.port = ok && port >= 1 && port <= 65535 ? port : 0;
    return proxy;
}

void UpdateSettingsPage::showProxy(const UpdateProxy &proxy)
{
    switch (proxy.mode) {
    case UpdateProxy::Mode::None: m_proxyNone->setChecked(true); break;
    case UpdateProxy::Mode::Custom: m_proxyCustom->setChecked(true); break;
    case UpdateProxy::Mode::System: m_proxySystem->setChecked(true); break;
    }
    m_proxyType->setCurrentIndex(m_proxyType->findData(int(proxy.type)));
    m_proxyHost->setText(proxy.host);
    m_proxyPort->setText(proxy.port > 0 ? QString::number(proxy.port) : QString());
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

void UpdateSettingsPage::clearSpeedSuffixes()
{
    for (int i = 0; i < m_mirror->count(); ++i)
        m_mirror->setItemText(i, m_mirror->itemData(i, SpeedBaseLabelRole).toString());
}

void UpdateSettingsPage::startSpeedTest()
{
    if (m_speedTesting) return;
    // 测直连（空串）、全部预置，以及合格且不与预置重复的自定义；无效自定义不发请求。
    QStringList prefixes{QString()};
    m_speedRows.clear();
    m_speedResults.clear();
    m_speedCustomPrefix.clear();
    m_speedSummaryShown = false;
    const auto presets = builtinMirrors();
    for (int i = 0; i < presets.size(); ++i) {
        prefixes << presets.at(i).prefix;
        m_speedRows.insert(presets.at(i).prefix, i);
    }
    const QString custom = normalizeMirrorPrefix(m_custom->text());
    if (!custom.isEmpty() && !prefixes.contains(custom)) {
        prefixes << custom;
        m_speedRows.insert(custom, m_mirror->count() - 1);
        m_speedCustomPrefix = custom;
    }
    clearSpeedSuffixes();
    // 先进入测速状态再发请求：无效前缀的结果可能在请求返回前就同步到达。
    m_speedTesting = true;
    m_speedProxy = stagedProxy();
    m_speedProxyStale = false;
    m_speedPending = QSet<QString>(prefixes.cbegin(), prefixes.cend());
    m_speedTest->setEnabled(false);
    m_speedTest->setText(tr("正在测速…"));
    m_result->setText(tr("正在测速…"));
    emit speedTestRequested(prefixes, SpeedTimeoutMs, stagedProxy());
}

void UpdateSettingsPage::showSourceProbeResult(
    const QString &prefix, bool ok, int elapsedMs, const QString &)
{
    if (!m_speedTesting || !m_speedPending.remove(prefix)) return;
    m_speedResults.insert(prefix, ok ? elapsedMs : -1);
    const int row = m_speedRows.value(prefix, -1);
    if (row < 0) return;
    const QString base = m_mirror->itemData(row, SpeedBaseLabelRole).toString();
    m_mirror->setItemText(row, ok ? tr("%1（%2 秒）").arg(base, seconds(elapsedMs))
                                  : tr("%1（不可用）").arg(base));
}

void UpdateSettingsPage::finishSourceProbes()
{
    if (!m_speedTesting) return;
    m_speedTesting = false;
    m_speedPending.clear();
    m_speedTest->setText(tr("一键测速"));
    refreshControls();
    // 本轮是按换掉之前的代理测的：结果已经丢了，不写总结。
    if (m_speedProxyStale) {
        m_speedProxyStale = false;
        return;
    }
    writeSpeedSummary();
}

void UpdateSettingsPage::writeSpeedSummary()
{
    m_speedSummaryShown = true;
    const int direct = m_speedResults.value(QString(), -1);
    QString bestPrefix;
    int best = -1;
    for (auto it = m_speedResults.cbegin(); it != m_speedResults.cend(); ++it) {
        if (it.key().isEmpty() || it.value() < 0) continue;
        if (best < 0 || it.value() < best || (it.value() == best && it.key() < bestPrefix)) {
            best = it.value();
            bestPrefix = it.key();
        }
    }
    const QString directPart = direct >= 0 ? tr("GitHub 直连 %1 秒").arg(seconds(direct))
                                           : tr("GitHub 直连不可用");
    QString mirrorPart = tr("镜像都不可用");
    if (best >= 0) {
        const QString name = m_mirror->itemData(m_speedRows.value(bestPrefix), SpeedBaseLabelRole).toString();
        mirrorPart = tr("最快的镜像：%1 %2 秒").arg(name, seconds(best));
    }
    m_result->setText(tr("%1，%2").arg(directPart, mirrorPart));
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

void UpdateSettingsPage::refreshControls()
{
    const bool inUse = mirrorInUse();
    const bool custom = customSelected();
    const bool invalid = inUse && custom && currentPrefix().isEmpty();
    m_mirror->setEnabled(inUse);
    m_custom->setEnabled(inUse && custom);
    m_error->setVisible(invalid);
    // 选「自定义代理」以外时三项置灰，填过的内容留着。没填全的代理不能拿去检查或测速。
    const bool customProxy = m_proxyCustom->isChecked();
    const bool proxyOk = stagedProxy().isComplete();
    for (QWidget *field : std::initializer_list<QWidget *>{m_proxyType, m_proxyHost, m_proxyPort})
        field->setEnabled(customProxy);
    m_proxyError->setVisible(!proxyOk);
    m_speedTest->setEnabled(m_updatesAvailable && !m_speedTesting && proxyOk);
    m_checkNow->setEnabled(m_updatesAvailable && proxyOk);
}

// 自定义框改成了另一个地址：「自定义」行上的后缀说的是旧地址，去掉；测速中的话旧地址的结果
// 之后即使到达也不采用。已经写好的总结若用到了它，按剩下的结果重写。
void UpdateSettingsPage::dropStaleCustomResult()
{
    if (m_speedCustomPrefix.isEmpty()) return;
    if (normalizeMirrorPrefix(m_custom->text()) == m_speedCustomPrefix) return;
    const int row = m_speedRows.take(m_speedCustomPrefix);
    m_mirror->setItemText(row, m_mirror->itemData(row, SpeedBaseLabelRole).toString());
    m_speedPending.remove(m_speedCustomPrefix);
    m_speedResults.remove(m_speedCustomPrefix);
    m_speedCustomPrefix.clear();
    if (!m_speedTesting && m_speedSummaryShown) writeSpeedSummary();
}

void UpdateSettingsPage::onMirrorChoiceChanged()
{
    dropStaleCustomResult();
    // 测速结果按各源单独标在下拉项上，与当前选择无关，换选择不清。
    refreshControls();
    emit commitAllowedChanged();
}

// 暂存的代理换了：已有的测速结果是按旧代理测的，不能再当成现在的数字。
// 没在测：清后缀和总结，与自定义镜像的 dropStaleCustomResult 一致。
// 正在测：本轮的请求还在服务那边跑，丢掉已收的和之后才到的旧代理结果，按钮保持「正在测速…」
// 直到服务报告本轮结束，结束时不写总结，也就不会和下一轮串在一起。
void UpdateSettingsPage::dropStaleProxyResults()
{
    if (m_speedProxyStale) return;
    if (m_speedTesting) {
        if (sameEffectiveProxy(m_speedProxy, stagedProxy())) return;
        m_speedProxyStale = true;
    } else {
        if (m_speedResults.isEmpty() && !m_speedSummaryShown) return;
        if (sameEffectiveProxy(m_speedProxy, stagedProxy())) return;
    }
    m_speedPending.clear();
    m_speedResults.clear();
    m_speedRows.clear();
    m_speedCustomPrefix.clear();
    m_speedSummaryShown = false;
    clearSpeedSuffixes();
    m_result->clear();
}

void UpdateSettingsPage::onProxyChanged()
{
    dropStaleProxyResults();
    refreshControls();
    emit commitAllowedChanged();
}
