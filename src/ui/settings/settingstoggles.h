#ifndef SETTINGSTOGGLES_H
#define SETTINGSTOGGLES_H

#include <QList>
#include <QPointer>

class QAbstractButton;
class QAction;
class QCheckBox;

// 复选框跟随 QAction：勾选、可用、文字、提示都以命令为准，点复选框即设置命令。
// 命令是唯一真源（顶栏门面、菜单与这里永远一致），复选框只是又一个门面。
void bindToggle(QCheckBox *box, QAction *action);
// 只同步勾选。用于状态栏置顶这类始终可用的按钮。
void bindToggle(QCheckBox *box, QAbstractButton *button);

// 打开设置窗口时给一组开关拍快照，取消时按 add 的顺序逐个还原。
// 顺序有意义：「显示前缀」必须最先加入，它一还原，依赖它的开关才会恢复可用，
// 后面的 setChecked 才落在正确的状态上。
class ToggleSnapshot
{
public:
    void add(QAction *action);
    void add(QAbstractButton *button);
    void capture();
    void revert();

private:
    struct Entry {
        QPointer<QAction> action;
        QPointer<QAbstractButton> button;
        bool checked = false;
    };
    QList<Entry> m_entries;
};

#endif
