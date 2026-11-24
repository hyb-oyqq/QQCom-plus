#include "settingsdialog.h"
#include "basicsettingspages.h"
#include "logsettingspage.h"
#include "sendsettingspage.h"
#include "updatesettingspage.h"
#include "ui/panels/traffic/trafficpanel.h"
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
    // 只定最小宽度，最小高度交给布局按页的内容算（见 addPage）。写死的高度会在页里
    // 多出提示行时裁掉底部的说明。
    setMinimumWidth(560);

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

    // 按枚举顺序加入。
    addPage(General, new GeneralSettingsPage(m_context));
    addPage(Appearance, new AppearanceSettingsPage(m_context));
    addPage(Display, new DisplaySettingsPage(m_context));
    addPage(Send, new SendSettingsPage(m_context));
    const auto actions = m_context.traffic ? m_context.traffic->settingsActions() : TrafficSettingsActions{};
    addPage(Log, new LogSettingsPage(m_context.traffic, actions.record, actions.openLog));
    m_updatePage = new UpdateSettingsPage(
        m_context.preferences, m_context.currentVersion, m_context.updatesAvailable);
    addPage(Update, m_updatePage);
    connect(m_updatePage, &UpdateSettingsPage::checkNowRequested, this, &SettingsDialog::checkNowRequested);
    connect(m_updatePage, &UpdateSettingsPage::speedTestRequested, this,
        &SettingsDialog::speedTestRequested);
    m_nav->setCurrentRow(0);
    refreshOkButton();
}

void SettingsDialog::addPage(Page page, SettingsPage *widget)
{
    auto *item = new QListWidgetItem(widget->title(), m_nav);
    item->setData(Qt::UserRole, int(page));
    // 页里有自动换行的说明，按最小提示算高度会少算换行后的几行。纵向取建议高度为下限，
    // 窗口最小高度就跟着最高的一页走，页里多出提示行时也跟着长。
    widget->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    m_pages->addWidget(widget);
    m_pageByKey.insert(int(page), widget);
    connect(widget, &SettingsPage::commitAllowedChanged, this, &SettingsDialog::refreshOkButton);
    // 每页只在这里记一次打开时的值，页自己的构造函数不再 capture。
    widget->capture();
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

QList<SettingsPage *> SettingsDialog::pagesInOrder() const
{
    QList<SettingsPage *> pages;
    for (int i = 0; i < m_pages->count(); ++i) {
        if (auto *page = qobject_cast<SettingsPage *>(m_pages->widget(i))) pages.append(page);
    }
    return pages;
}

bool SettingsDialog::commitAllowed() const
{
    for (const auto *page : pagesInOrder()) {
        if (!page->canCommit()) return false;
    }
    return true;
}

void SettingsDialog::accept()
{
    // 回车、按钮之外的调用也会走到这里，所以闸要设在 accept 本身，不能只靠禁用按钮。
    if (!commitAllowed()) return;
    // 先问完再提交：任何一页不同意，就一页都不提交、窗口留着。
    for (auto *page : pagesInOrder())
        if (!page->confirmCommit()) return;
    for (auto *page : pagesInOrder()) page->commit();
    if (m_context.preferences) m_context.preferences->sync();
    QDialog::accept();
}

void SettingsDialog::reject()
{
    for (auto *page : pagesInOrder()) page->revert();
    QDialog::reject();
}

void SettingsDialog::setUpdatesAvailable(bool available)
{
    m_context.updatesAvailable = available;
    if (m_updatePage) m_updatePage->setUpdatesAvailable(available);
}

void SettingsDialog::refreshLastCheck()
{
    if (m_updatePage) m_updatePage->refreshLastCheck();
}

void SettingsDialog::showSourceProbeResult(
    const QString &prefix, bool ok, int elapsedMs, const QString &message)
{
    if (m_updatePage) m_updatePage->showSourceProbeResult(prefix, ok, elapsedMs, message);
}

void SettingsDialog::finishSourceProbes()
{
    if (m_updatePage) m_updatePage->finishSourceProbes();
}

void SettingsDialog::refreshOkButton()
{
    m_buttons->button(QDialogButtonBox::Ok)->setEnabled(commitAllowed());
}
