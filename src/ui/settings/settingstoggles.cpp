#include "settingstoggles.h"

#include <QAbstractButton>
#include <QAction>
#include <QCheckBox>

void bindToggle(QCheckBox *box, QAction *action)
{
    if (!box || !action) return;
    const auto sync = [box, action] {
        box->setText(action->text());
        box->setToolTip(action->toolTip());
        box->setEnabled(action->isEnabled());
        // 面板在联动里会拦住 toggled 再改勾选，只有 changed 到得了这里。
        if (box->isChecked() != action->isChecked()) box->setChecked(action->isChecked());
    };
    sync();
    // 两个方向都带"值相同就不动手"的判断，不会形成回路。
    QObject::connect(action, &QAction::toggled, box, [box](bool on) {
        if (box->isChecked() != on) box->setChecked(on);
    });
    QObject::connect(action, &QAction::changed, box, sync);
    QObject::connect(box, &QCheckBox::toggled, action, [action](bool on) {
        if (action->isChecked() != on) action->setChecked(on);
    });
}

void bindToggle(QCheckBox *box, QAbstractButton *button)
{
    if (!box || !button) return;
    box->setChecked(button->isChecked());
    QObject::connect(button, &QAbstractButton::toggled, box, [box](bool on) {
        if (box->isChecked() != on) box->setChecked(on);
    });
    QObject::connect(box, &QCheckBox::toggled, button, [button](bool on) {
        if (button->isChecked() != on) button->setChecked(on);
    });
}

void ToggleSnapshot::add(QAction *action)
{
    Entry entry;
    entry.action = action;
    m_entries.append(entry);
}

void ToggleSnapshot::add(QAbstractButton *button)
{
    Entry entry;
    entry.button = button;
    m_entries.append(entry);
}

void ToggleSnapshot::capture()
{
    for (auto &entry : m_entries) {
        if (entry.action) entry.checked = entry.action->isChecked();
        else if (entry.button) entry.checked = entry.button->isChecked();
    }
}

void ToggleSnapshot::revert()
{
    for (const auto &entry : m_entries) {
        if (entry.action) entry.action->setChecked(entry.checked);
        else if (entry.button) entry.button->setChecked(entry.checked);
    }
}
