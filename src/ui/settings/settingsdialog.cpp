#include "settingsdialog.h"
#include "basicsettingspages.h"
#include "persistence/preferencesstore.h"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QListWidget>
#include <QPushButton>
#include <QStackedWidget>
#include <QVBoxLayout>

SettingsDialog::SettingsDialog(const SettingsContext &context, QWidget *parent)
    : QDialog(parent), m_context(context)
{
    setObjectName(QStringLiteral("settingsDialog"));
    setWindowTitle(tr("设置"));
    setMinimumSize(560, 400);

    auto *root = new QVBoxLayout(this);
    auto *body = new QHBoxLayout;
    m_nav = new QListWidget(this);
    m_nav->setObjectName(QStringLiteral("settingsNav"));
    m_nav->setFixedWidth(140);
    m_pages = new QStackedWidget(this);
    m_pages->setObjectName(QStringLiteral("settingsPages"));
    body->addWidget(m_nav);
    body->addWidget(m_pages, 1);
    root->addLayout(body, 1);

    auto *footer = new QHBoxLayout;
    m_restoreDefaults = new QPushButton(tr("恢复默认"), this);
    m_restoreDefaults->setObjectName(QStringLiteral("settingsRestoreDefaults"));
    m_restoreDefaults->setAutoDefault(false);
    m_buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    m_buttons->setObjectName(QStringLiteral("settingsButtons"));
    m_buttons->button(QDialogButtonBox::Ok)->setText(tr("确定"));
    m_buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    footer->addWidget(m_restoreDefaults);
    footer->addStretch(1);
    footer->addWidget(m_buttons);
    root->addLayout(footer);

    connect(m_buttons, &QDialogButtonBox::accepted, this, &SettingsDialog::accept);
    connect(m_buttons, &QDialogButtonBox::rejected, this, &SettingsDialog::reject);
    connect(m_nav, &QListWidget::currentRowChanged, m_pages, &QStackedWidget::setCurrentIndex);
    connect(m_restoreDefaults, &QPushButton::clicked, this, [this] {
        // 只作用于当前页，别的页的预览状态不动。
        if (auto *current = qobject_cast<SettingsPage *>(m_pages->currentWidget()))
            current->restoreDefaults();
    });

    // 按枚举顺序加入；Send、Log、Update 随后续任务补上。
    addPage(General, new GeneralSettingsPage(m_context));
    addPage(Appearance, new AppearanceSettingsPage(m_context));
    addPage(Display, new DisplaySettingsPage(m_context));
    m_nav->setCurrentRow(0);
    refreshOkButton();
}

void SettingsDialog::addPage(Page page, SettingsPage *widget)
{
    auto *item = new QListWidgetItem(widget->title(), m_nav);
    item->setData(Qt::UserRole, int(page));
    m_pages->addWidget(widget);
    m_pageByKey.insert(int(page), widget);
    connect(widget, &SettingsPage::commitAllowedChanged, this, &SettingsDialog::refreshOkButton);
}

void SettingsDialog::setCurrentPage(Page page)
{
    for (int row = 0; row < m_nav->count(); ++row) {
        if (m_nav->item(row)->data(Qt::UserRole).toInt() == int(page)) {
            m_nav->setCurrentRow(row);
            return;
        }
    }
}

SettingsDialog::Page SettingsDialog::currentPage() const
{
    const auto *item = m_nav->currentItem();
    return item ? Page(item->data(Qt::UserRole).toInt()) : General;
}

SettingsPage *SettingsDialog::page(Page page) const
{
    return m_pageByKey.value(int(page), nullptr);
}

void SettingsDialog::accept()
{
    for (auto *page : std::as_const(m_pageByKey)) page->commit();
    if (m_context.preferences) m_context.preferences->sync();
    QDialog::accept();
}

void SettingsDialog::reject()
{
    for (auto *page : std::as_const(m_pageByKey)) page->revert();
    QDialog::reject();
}

void SettingsDialog::refreshOkButton()
{
    bool allowed = true;
    for (const auto *page : std::as_const(m_pageByKey)) allowed = allowed && page->canCommit();
    m_buttons->button(QDialogButtonBox::Ok)->setEnabled(allowed);
}
