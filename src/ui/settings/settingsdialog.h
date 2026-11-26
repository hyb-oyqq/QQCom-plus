#ifndef SETTINGSDIALOG_H
#define SETTINGSDIALOG_H

#include "ui/appearance/appearancesettings.h"
#include "update/updateroute.h"

#include <QDialog>
#include <QHash>
#include <functional>

class PreferencesStore;
class SendPanel;
class SettingsPage;
class TrafficPanel;
class QAbstractButton;
class QAction;
class QDialogButtonBox;
class QListWidget;
class QPushButton;
class QStackedWidget;
class UpdateSettingsPage;

// 各页要绑定的状态持有者。设置窗口不拥有它们，只在页内做预览与还原。
struct SettingsContext {
    PreferencesStore *preferences = nullptr;
    TrafficPanel *traffic = nullptr;
    SendPanel *sender = nullptr;     // 发送区：「文本编码」
    QAbstractButton *stayOnTop = nullptr;
    // 专家模式：确定时才生效。confirmLeaveExpert 在从专家切到精简时询问（false 表示用户拒绝）；
    // setExpertMode 只落实，不再询问。
    std::function<bool()> expertMode;
    std::function<bool()> confirmLeaveExpert;
    std::function<void(bool)> setExpertMode;
    QAction *clearOnEnter = nullptr; // 发送区「回车清空」
    QAction *commandWrap = nullptr;  // 快捷指令表「换行」
    std::function<QString()> colorScheme;                // "light" | "dark" | "system"
    std::function<void(const QString &)> setColorScheme; // 应用并保存
    // 主色、背景图与面板效果。appearance 取当前正在显示的外观；previewAppearance 只套用、不写偏好、
    // 不复制图片；commitAppearance 在确定时调用：必要时把图复制进配置目录，写偏好并套用，
    // 失败返回 false 并给出 *error。backgroundChanged 为假（图与打开时相同）时不动背景图的偏好和文件。
    std::function<Appearance::Settings()> appearance;
    std::function<void(const Appearance::Settings &)> previewAppearance;
    std::function<bool(const Appearance::Settings &, bool backgroundChanged, QString *error)> commitAppearance;
    QString currentVersion;       // 更新页显示
    bool updatesAvailable = false; // 有更新服务时「立即检查」「一键测速」才可用
};

// 设置窗口：左侧页签、右侧页面、底部「恢复默认 / 确定 / 取消」。
// 窗口内的改动立即预览；确定保留，取消、Esc、标题栏关闭都还原到打开时的值。
class SettingsDialog final : public QDialog
{
    Q_OBJECT
public:
    enum Page { General, Appearance, Display, Send, Log, Update };
    explicit SettingsDialog(const SettingsContext &context, QWidget *parent = nullptr);

    void setCurrentPage(Page page);
    Page currentPage() const;
    SettingsPage *page(Page page) const; // 尚未加入的页返回 nullptr

    // 任何一页 canCommit() 为假、或 confirmCommit() 被拒绝时什么都不做：不提交也不关闭。
    void accept() override; // 各页 commit()，preferences->sync()
    void reject() override; // 各页 revert()

    // 更新页相关：转发给更新页，页还没加入时无事发生。
    void setUpdatesAvailable(bool available);
    void refreshLastCheck();
    void showSourceProbeResult(const QString &prefix, bool ok, int elapsedMs, const QString &message);
    void finishSourceProbes();

signals:
    // 更新页「立即检查」：带着页面上暂存、尚未「确定」的线路、前缀与代理。
    void checkNowRequested(const QString &routeKey, const QString &mirrorPrefix, const UpdateProxy &proxy);
    // 更新页「一键测速」：要测的前缀（空串是直连）、单项超时与页面上暂存的代理。
    void speedTestRequested(const QStringList &prefixes, int timeoutMs, const UpdateProxy &proxy);

private:
    void addPage(Page page, SettingsPage *widget);
    void refreshOkButton();
    bool commitAllowed() const;
    // 按页签（枚举）顺序，不依赖哈希表的遍历顺序：提交与还原的先后有意义。
    QList<SettingsPage *> pagesInOrder() const;

    SettingsContext m_context;
    QListWidget *m_nav = nullptr;
    QStackedWidget *m_pages = nullptr;
    QPushButton *m_restoreDefaults = nullptr;
    QDialogButtonBox *m_buttons = nullptr;
    QHash<int, SettingsPage *> m_pageByKey;
    UpdateSettingsPage *m_updatePage = nullptr;
};

#endif
