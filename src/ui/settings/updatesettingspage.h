#ifndef UPDATESETTINGSPAGE_H
#define UPDATESETTINGSPAGE_H

#include "settingspage.h"

class PreferencesStore;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QRadioButton;

// 更新：检查入口、启动时自动检查、更新线路与镜像。偏好全部暂存到「确定」，
// 「立即检查」「测试」是即时动作，经信号交给 MainWindow 转给更新服务。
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
    // 只采用与当前所选前缀相同的结果；换了镜像之后才到的旧结果不显示。
    void showMirrorProbeResult(const QString &prefix, bool ok, int elapsedMs, const QString &message);

signals:
    // 页面上暂存的线路键与规范化前缀（自定义且不合格时为空）。
    void checkNowRequested(const QString &routeKey, const QString &mirrorPrefix);
    void mirrorProbeRequested(const QString &prefix);

private:
    // 当前选择对应的规范化前缀；自定义且不合格时为空。
    QString currentPrefix() const;
    QString selectedRouteKey() const;
    bool customSelected() const;
    bool mirrorInUse() const; // 线路不是「只连 GitHub」
    void refreshMirrorControls();
    void onMirrorChoiceChanged();

    PreferencesStore *m_preferences = nullptr;
    bool m_updatesAvailable = false;
    // 打开时的生效值，commit 只写与之不同的键。
    bool m_initialAutoCheck = true;
    QString m_initialRoute;
    QString m_initialPrefix;
    QLabel *m_lastCheck = nullptr;
    QPushButton *m_checkNow = nullptr;
    QCheckBox *m_autoCheck = nullptr;
    QRadioButton *m_routeAuto = nullptr;
    QRadioButton *m_routeMirror = nullptr;
    QRadioButton *m_routeDirect = nullptr;
    QComboBox *m_mirror = nullptr;
    QLineEdit *m_custom = nullptr;
    QLabel *m_error = nullptr;
    QPushButton *m_test = nullptr;
    QLabel *m_result = nullptr;
};

#endif
