#ifndef UPDATESETTINGSPAGE_H
#define UPDATESETTINGSPAGE_H

#include "settingspage.h"
#include "update/updateroute.h"

#include <QHash>
#include <QSet>
#include <QStringList>

class PreferencesStore;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QRadioButton;

// 更新：检查入口、启动时自动检查、更新线路与镜像、网络代理。偏好全部暂存到「确定」，
// 「立即检查」「一键测速」是即时动作，带着页面上暂存的设置经信号交给 MainWindow 转给更新服务。
class UpdateSettingsPage final : public SettingsPage
{
    Q_OBJECT
public:
    UpdateSettingsPage(PreferencesStore *preferences, const QString &currentVersion,
        bool updatesAvailable, QWidget *parent = nullptr);
    QString title() const override;
    void capture() override;
    void revert() override {} // 偏好未动过，没有要还原的
    void commit() override;
    void restoreDefaults() override;
    bool canCommit() const override;

    // 更新服务不可用（快照、探针等运行方式）时，两个即时按钮置灰。
    void setUpdatesAvailable(bool available);
    void refreshLastCheck();
    // 「一键测速」的单项结果与整轮结束。只在测速中、且属于本轮尚未回报的前缀时采用，
    // 其余（上一轮遗留、重复、已结束之后才到）一律丢弃。
    void showSourceProbeResult(const QString &prefix, bool ok, int elapsedMs, const QString &message);
    void finishSourceProbes();

signals:
    // 页面上暂存的线路键、规范化前缀（自定义且不合格时为空）与代理。
    void checkNowRequested(const QString &routeKey, const QString &mirrorPrefix, const UpdateProxy &proxy);
    // 一键测速：直连（空串）、全部预置镜像与有效的自定义镜像，每项最多等 timeoutMs，经页面上暂存的代理。
    void speedTestRequested(const QStringList &prefixes, int timeoutMs, const UpdateProxy &proxy);

private:
    // 当前选择对应的规范化前缀；自定义且不合格时为空。
    QString currentPrefix() const;
    QString selectedRouteKey() const;
    bool customSelected() const;
    bool mirrorInUse() const; // 线路不是「只连 GitHub」
    // 页面上暂存的代理：地址去空白，端口不是 1–65535 的整数按未填（0）。
    UpdateProxy stagedProxy() const;
    void showProxy(const UpdateProxy &proxy);
    void refreshControls();
    void onMirrorChoiceChanged();
    void onProxyChanged();
    void startSpeedTest();
    void clearSpeedSuffixes();
    void writeSpeedSummary();
    void dropStaleCustomResult();
    void dropStaleProxyResults();

    PreferencesStore *m_preferences = nullptr;
    bool m_updatesAvailable = false;
    // 打开时的生效值，commit 只写与之不同的键。
    bool m_initialAutoCheck = true;
    QString m_initialRoute;
    QString m_initialPrefix;
    UpdateProxy m_initialProxy;
    QLabel *m_lastCheck = nullptr;
    QPushButton *m_checkNow = nullptr;
    QCheckBox *m_autoCheck = nullptr;
    QRadioButton *m_routeAuto = nullptr;
    QRadioButton *m_routeMirror = nullptr;
    QRadioButton *m_routeDirect = nullptr;
    QComboBox *m_mirror = nullptr;
    QLineEdit *m_custom = nullptr;
    QLabel *m_error = nullptr;
    QPushButton *m_speedTest = nullptr;
    QLabel *m_result = nullptr;
    QRadioButton *m_proxySystem = nullptr;
    QRadioButton *m_proxyNone = nullptr;
    QRadioButton *m_proxyCustom = nullptr;
    QComboBox *m_proxyType = nullptr;
    QLineEdit *m_proxyHost = nullptr;
    QLineEdit *m_proxyPort = nullptr;
    QLabel *m_proxyError = nullptr;
    // 本轮测速：尚未回报的前缀、各前缀对应的下拉项、已回报的耗时（-1 不可用）。
    bool m_speedTesting = false;
    QSet<QString> m_speedPending;
    QHash<QString, int> m_speedRows;
    QHash<QString, int> m_speedResults;
    // 本轮测的自定义地址（没测或与预置重复时为空）：「自定义」行的后缀只属于这个地址。
    QString m_speedCustomPrefix;
    bool m_speedSummaryShown = false;
    // 本轮测速时暂存的代理，以及本轮是否已因代理变了而作废（作废的一轮只等服务报告结束）。
    UpdateProxy m_speedProxy;
    bool m_speedProxyStale = false;
};

#endif
