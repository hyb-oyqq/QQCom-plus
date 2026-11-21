#ifndef SETTINGSDIALOG_H
#define SETTINGSDIALOG_H

#include <QDialog>
#include <QHash>
#include <functional>

class PreferencesStore;
class SettingsPage;
class TrafficPanel;
class QAbstractButton;
class QDialogButtonBox;
class QListWidget;
class QPushButton;
class QStackedWidget;

// 各页要绑定的状态持有者。设置窗口不拥有它们，只在页内做预览与还原。
struct SettingsContext {
    PreferencesStore *preferences = nullptr;
    TrafficPanel *traffic = nullptr;
    QAbstractButton *stayOnTop = nullptr;
    std::function<QString()> colorScheme;                // "light" | "dark" | "system"
    std::function<void(const QString &)> setColorScheme; // 应用并保存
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

    void accept() override; // 各页 commit()，preferences->sync()
    void reject() override; // 各页 revert()

private:
    void addPage(Page page, SettingsPage *widget);
    void refreshOkButton();

    SettingsContext m_context;
    QListWidget *m_nav = nullptr;
    QStackedWidget *m_pages = nullptr;
    QPushButton *m_restoreDefaults = nullptr;
    QDialogButtonBox *m_buttons = nullptr;
    QHash<int, SettingsPage *> m_pageByKey;
};

#endif
