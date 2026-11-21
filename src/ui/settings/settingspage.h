#ifndef SETTINGSPAGE_H
#define SETTINGSPAGE_H

#include <QString>
#include <QVBoxLayout>
#include <QWidget>

// 设置窗口里的一页。统一的预览语义：页内控件一改就立刻作用到程序，
// 窗口打开时 capture() 记下原值，取消 / Esc / 关窗走 revert() 还原，
// 确定走 commit()。各页互不牵连，「恢复默认」只作用于当前页。
class SettingsPage : public QWidget
{
    Q_OBJECT
public:
    using QWidget::QWidget;
    virtual QString title() const = 0;
    virtual void capture() = 0;          // 打开时记下当前值
    virtual void revert() = 0;           // 取消、Esc、关窗
    virtual void commit() {}             // 确定
    virtual void restoreDefaults() = 0;  // 只作用于本页
    virtual bool canCommit() const { return true; }

signals:
    void commitAllowedChanged();
};

// 各页共用的页边距与间距。
inline QVBoxLayout *settingsPageLayout(QWidget *page)
{
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(10);
    return layout;
}

#endif
