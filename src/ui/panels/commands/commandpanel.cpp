#include "commandpanel.h"
#include "commandtablewidget.h"
#include "exportgroupsdialog.h"
#include "app/commandformats.h"
#include "app/commandmanager.h"
#include "app/commandsendscheduler.h"
#include "persistence/preferencesstore.h"
#include "domain/commanditem.h"
#include "ui/common/styledialogs.h"
#include <QAction>
#include <QComboBox>
#include <QDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QResizeEvent>
#include <QShowEvent>
#include <QTimer>
#include <QVBoxLayout>

CommandPanel::CommandPanel(QWidget *parent) : QWidget(parent)
{
    setupUi();
    m_scheduler = new CommandSendScheduler(this);
    connect(m_scheduler, &CommandSendScheduler::runStarted,
            m_commandTable, &CommandTableWidget::beginSendRun);
    connect(m_scheduler, &CommandSendScheduler::commandReady, this,
            [this](int row, const CommandItem &command) {
                m_commandTable->setSendCursor(row);
                emit sendCommand(command);
            });
    connect(m_scheduler, &CommandSendScheduler::finished, this, [this] {
        m_commandTable->setBatchLooping(false);
        m_commandTable->endSendRun();
    });

    // 连接 CommandManager 信号
    connect(CommandManager::instance(), &CommandManager::setsChanged,
            this, &CommandPanel::refreshSetComboBox);

    refreshSetComboBox();

    // 构造完就把默认收起落到控件上（最大宽度 0、内容隐藏）。不能只靠 m_expanded 的
    // 初值——那是"状态"不是"几何"。没有保存过展开状态时保持收起；读到上次展开再打开。
    applyExpandedState();
}

void CommandPanel::setupUi()
{
    m_mainLayout = new QVBoxLayout(this);
    // 左右边距按面板当前宽度等比给（QSS 给不出"随宽度变化"的值），上下保持 4px。
    // 见 updateMargins：拖动右侧分栏边框时这里会跟着重算。
    m_mainLayout->setContentsMargins(4, 4, 4, 4);
    m_mainLayout->setSpacing(4);

    // 顶部工具栏（单行铺开）- 放入容器以便整体控制显示/隐藏
    m_topBarWidget = new QWidget(this);
    auto *topBar = new QHBoxLayout(m_topBarWidget);
    topBar->setContentsMargins(0, 0, 0, 0);

    m_setComboBox = new QComboBox(m_topBarWidget);
    m_setComboBox->setObjectName(QStringLiteral("commandSetSelector"));
    m_setComboBox->setMinimumWidth(120);
    connect(m_setComboBox, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &CommandPanel::onCurrentSetChanged);

    // 撤销/重做已移除：指令面板的编辑都是"所见即所得"的即时落库，撤销栈带来的
    // 隐蔽状态反而让用户困惑（用户钦定）。
    m_addSetButton = new QPushButton(tr("添加"), m_topBarWidget);
    m_removeSetButton = new QPushButton(tr("删除"), m_topBarWidget);
    m_renameSetButton = new QPushButton(tr("重命名"), m_topBarWidget);
    m_renameSetButton->setObjectName(QStringLiteral("renameCommandSet"));
    m_importButton = new QPushButton(tr("导入"), m_topBarWidget);
    m_exportButton = new QPushButton(tr("导出"), m_topBarWidget);
    // 内容换行是低频项，只作为命令放在设置窗口「发送」页，分组栏不再占位置。
    // 默认不勾。指令列表以密行为主，长指令要折行时再打开。
    m_wrapAction = new QAction(tr("快捷指令换行"), this);
    m_wrapAction->setObjectName(QStringLiteral("commandContentWrap"));
    m_wrapAction->setCheckable(true);
    m_wrapAction->setToolTip(tr("发送框单行显示，过长内容末尾省略。勾选后按列宽自动换行"));

    connect(m_addSetButton, &QPushButton::clicked, this, &CommandPanel::onAddSetClicked);
    connect(m_removeSetButton, &QPushButton::clicked, this, &CommandPanel::onRemoveSetClicked);
    connect(m_renameSetButton, &QPushButton::clicked, this, &CommandPanel::onRenameSetClicked);
    connect(m_importButton, &QPushButton::clicked, this, &CommandPanel::onImportClicked);
    connect(m_exportButton, &QPushButton::clicked, this, &CommandPanel::onExportClicked);
    connect(m_wrapAction, &QAction::toggled, this, &CommandPanel::onContentWrapToggled);

    topBar->addWidget(new QLabel(tr("分组:"), m_topBarWidget));
    topBar->addWidget(m_setComboBox);
    topBar->addWidget(m_addSetButton);
    topBar->addWidget(m_removeSetButton);
    topBar->addWidget(m_renameSetButton);
    topBar->addStretch();
    topBar->addWidget(m_importButton);
    topBar->addWidget(m_exportButton);

    // 顶栏铺开要多宽，只记下来给「展开面板」当起步宽度。
    // 不再写成控件下限：下限会经分栏回到主窗口，手动把窗口拖窄时被顶住。
    {
        int wanted = topBar->spacing() * (topBar->count() - 1);
        for (int i = 0; i < topBar->count(); ++i) {
            if (auto *item = topBar->itemAt(i)) {
                if (item->spacerItem()) continue; // 弹性空档不占最小宽度
                if (auto *widget = item->widget()) wanted += widget->sizeHint().width();
            }
        }
        m_topBarMinimumWidth = wanted;
    }
    m_mainLayout->addWidget(m_topBarWidget);

    // 指令表格：只有一份列表，周期发送与协议解析页已移除
    m_commandTable = new CommandTableWidget(this);
    connect(m_commandTable, &CommandTableWidget::commandsChanged,
            this, &CommandPanel::onCommandsChanged);
    connect(m_commandTable, &CommandTableWidget::moveCommandsRequested,
            this, &CommandPanel::onMoveCommandsRequested);
    connect(m_commandTable, &CommandTableWidget::structureAboutToChange,
            this, &CommandPanel::onBatchSendStopRequested);
    connect(m_commandTable, &CommandTableWidget::sendCommand,
            this, &CommandPanel::onSendCommand);
    connect(m_commandTable, &CommandTableWidget::batchSendRequested,
            this, &CommandPanel::onBatchSendRequested);
    connect(m_commandTable, &CommandTableWidget::batchSendStopRequested,
            this, &CommandPanel::onBatchSendStopRequested);

    m_mainLayout->addWidget(m_commandTable, 1);
}

void CommandPanel::setPreferencesStore(PreferencesStore *store)
{
    m_preferences = store;
    loadPreferences();
}

void CommandPanel::setExpanded(bool expanded)
{
    // 面板整体的收起/展开由监视区「扩展」开关驱动（见 TrafficPanel::setCommandPanelExpanded）。
    // 这里只负责把内容区收起来——外侧的分栏会跟着缩到只剩工具栏那条宽。
    if (m_expanded == expanded) return;
    m_expanded = expanded;
    applyExpandedState();
    savePreferences();
    emit expandedChanged(m_expanded);  // 通知主窗口调整分割器
}

void CommandPanel::applyExpandedState()
{
    // 折叠时隐藏顶部工具栏和指令表格，为数据显示让出空间
    if (m_topBarWidget) m_topBarWidget->setVisible(m_expanded);
    if (m_commandTable) m_commandTable->setVisible(m_expanded);

    if (m_expanded) {
        // 展开时的最小宽度 = max(表格内容所需宽度, 顶栏铺开所需宽度) + 左右内边距。
        // 之前写死 520：窗口窄的时候分栏仍会把面板压到 520 以下，顶栏的"分组"下拉与
        // 表格末尾的「≡」手柄列就被压没了（用户反馈）。改成从内容算出来的宽度，
        // 并把内边距加回去，才顶得住挤压。
        if (m_commandTable) {
            m_commandTable->refreshColumnWidths();
            m_commandTableMinimumWidth = m_commandTable->minimumContentWidth();
        }
        const int side = m_mainLayout->contentsMargins().left()
            + m_mainLayout->contentsMargins().right();
        const int wanted = qMax(m_commandTableMinimumWidth, m_topBarMinimumWidth) + side;
        m_expandedMinimumWidth = qMax(wanted, 520); // 展开时窗口加宽用的首选宽度，不是拖动下限
        setMinimumWidth(0);
        setMaximumWidth(QWIDGETSIZE_MAX);
    } else {
        setMinimumWidth(0);
        // 折叠后面板宽度为 0，完全隐藏
        setMaximumWidth(0);
    }

    updateMargins();
}

void CommandPanel::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    // 拖动右侧分栏边框只改变本控件宽度，布局不会替我们做这件事：宽度变了就重算
    // 内边距。表格那一列是 stretch（QHeaderView::Stretch），Qt 自己会跟着宽度重排，
    // 不必在这里插手，否则会和"发送列按最长名称自适应"打架。
    updateMargins();
}

void CommandPanel::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    updateMargins();
    // 首次显示时表格宽度到这里才定型：让发送列按可用宽度再量一次
    if (m_commandTable) m_commandTable->refreshColumnWidths();
}

void CommandPanel::updateMargins()
{
    if (!m_mainLayout) return;

    // 面板越宽，左右留白越大——但只在很窄的区间内变化（4~10px），避免宽面板反而
    // 把内容挤得离边框太近。上下保持 4px：纵向空间永远让给数据区。
    const int panelWidth = QWidget::width();
    const int side = qBound(4, (panelWidth - 400) / 80 + 4, 10);
    if (m_mainLayout->contentsMargins().left() == side
        && m_mainLayout->contentsMargins().top() == 4) {
        return;
    }
    m_mainLayout->setContentsMargins(side, 4, side, 4);
}

void CommandPanel::onCurrentSetChanged(int index)
{
    if (index < 0) return;
    // 下拉框重建期间的伪变更：不回写、不重载，交给 refreshSetComboBox 自己收尾
    if (m_updatingSets) return;

    QUuid setId = m_setComboBox->itemData(index).toUuid();
    if (setId.isNull() || setId == m_currentSetId) return;

    // 保存旧的指令集（静默回写，不触发 setsChanged）
    saveCurrentSet();

    // 加载新的指令集
    m_currentSetId = setId;
    CommandSet set = CommandManager::instance()->getSet(setId);
    m_commandTable->setCommandSet(set);
    // 只改下拉框也要落盘。否则退出前没再编辑指令、没再展开/收起，这次选择就丢了。
    savePreferences();
}

void CommandPanel::onAddSetClicked()
{
    bool ok;
    QString name = StyleDialogs::getText(this, tr("添加指令集"),
                                         tr("指令集名称:"),
                                         tr("新指令集"), &ok);
    if (!ok || name.trimmed().isEmpty()) return;

    CommandSet newSet(name.trimmed());
    CommandManager::instance()->addSet(newSet);
    savePreferences();

    // 选中新增的指令集
    for (int i = 0; i < m_setComboBox->count(); ++i) {
        if (m_setComboBox->itemData(i).toUuid() == newSet.id) {
            m_setComboBox->setCurrentIndex(i);
            break;
        }
    }
}

void CommandPanel::onRemoveSetClicked()
{
    if (m_setComboBox->count() <= 1) {
        StyleDialogs::warning(this, tr("无法删除"), tr("至少保留一个指令集"));
        return;
    }

    QUuid currentId = m_setComboBox->currentData().toUuid();
    if (currentId.isNull()) return;

    QString message = tr("确定要删除指令集 \"%1\" 吗？").arg(m_setComboBox->currentText());
    if (!StyleDialogs::question(this, tr("删除确认"), message)) return;

    CommandManager::instance()->removeSet(currentId);
    savePreferences();
}

void CommandPanel::onRenameSetClicked()
{
    QUuid currentId = m_setComboBox->currentData().toUuid();
    if (currentId.isNull()) return;

    CommandSet set = CommandManager::instance()->getSet(currentId);

    bool ok;
    const QString name = StyleDialogs::getText(this, tr("重命名指令集"),
                                               tr("指令集名称:"),
                                               set.name, &ok).trimmed();
    if (!ok || name.isEmpty() || name == set.name) return;

    // 对话框运行期间可能收到外部更新；只修改最新分组的名称。
    set = CommandManager::instance()->getSet(currentId);
    if (set.id.isNull()) return;
    set.name = name;
    // 名称显示在下拉框中，更新后需要广播，让当前选中项立即显示新名称。
    CommandManager::instance()->updateSet(currentId, set, true);
    savePreferences();
}

void CommandPanel::onImportClicked()
{
    QString filePath = StyleDialogs::getOpenFileName(this, tr("导入指令集"),
                                                     QString(),
                                                     tr("指令集文件，含 VOFA+ (*.json *.port *.blemsg);;所有文件 (*.*)"));
    if (filePath.isEmpty()) return;

    QString errorMessage;
    QString detectedLabel;
    bool success = CommandManager::instance()->importFromFile(filePath, errorMessage,
                                                              &detectedLabel);

    if (success) {
        StyleDialogs::information(this, tr("导入成功"),
                                 tr("已按 %1 格式导入指令集").arg(detectedLabel));
        savePreferences();
    } else {
        StyleDialogs::critical(this, tr("导入失败"), errorMessage);
    }
}

void CommandPanel::onExportClicked()
{
    QList<CommandSet> sets = CommandManager::instance()->allSets();
    if (sets.isEmpty()) {
        StyleDialogs::information(this, tr("没有可导出的分组"), tr("当前没有任何指令集"));
        return;
    }

    // 先把界面上还没落模型的最后一次编辑同步进来，否则导出的会少这一下改动
    saveCurrentSet();
    sets = CommandManager::instance()->allSets();

    ExportGroupsDialog dialog(sets, this);
    if (dialog.exec() != QDialog::Accepted) return;

    QList<CommandSet> selected = dialog.selectedSets();
    if (selected.isEmpty()) {
        StyleDialogs::warning(this, tr("未选择分组"), tr("请至少勾选一个分组"));
        return;
    }

    const CommandFormats::Format format = dialog.format();
    const QString defaultName = QStringLiteral("commands.%1").arg(CommandFormats::suffix(format));

    QString filePath = StyleDialogs::getSaveFileName(this, tr("导出指令集"),
                                                    defaultName,
                                                    CommandFormats::saveFilter(format));
    if (filePath.isEmpty()) return;

    QString errorMessage;
    if (CommandManager::instance()->exportToFile(filePath, format, selected, errorMessage)) {
        StyleDialogs::information(this, tr("导出成功"),
                                 tr("指令集已导出到:\n%1").arg(filePath));
    } else {
        StyleDialogs::critical(this, tr("导出失败"), errorMessage);
    }
}

void CommandPanel::onContentWrapToggled(bool wrap)
{
    if (m_commandTable) m_commandTable->setContentWordWrap(wrap);
    if (m_wrapAction) {
        m_wrapAction->setToolTip(wrap
            ? tr("发送框按列宽自动换行。取消勾选后改回单行，过长内容末尾省略")
            : tr("发送框单行显示，过长内容末尾省略。勾选后按列宽自动换行"));
    }
    savePreferences();
}

bool CommandPanel::hasActiveCommandEditor() const
{
    return m_commandTable && m_commandTable->hasActiveEditor();
}

bool CommandPanel::hasPendingSends() const
{
    return (m_scheduler && m_scheduler->isActive()) || m_pendingSingleSends > 0;
}

void CommandPanel::onCommandsChanged()
{
    saveCurrentSet();
    savePreferences();
}

void CommandPanel::onMoveCommandsRequested(const QList<int> &rows, const QUuid &targetSetId)
{
    if (CommandManager::instance()->moveCommands(m_currentSetId, targetSetId, rows)) savePreferences();
}

void CommandPanel::onSendCommand(const CommandItem &cmd)
{
    // 只负责"按用户填的延时等一拍再发"，怎么发、发去哪由组合根决定：
    // 编码与结尾符在 MainWindow::handleCommandSend 里按统一规则处理，目标取发送区
    // 当前选择。命令面板不碰字节、不碰目标——它是"内容与时机"的来源，仅此而已。
    ++m_pendingSingleSends;
    QTimer::singleShot(qMax(0, cmd.delayMs), this, [this, cmd, epoch = m_singleSendEpoch] {
        if (epoch != m_singleSendEpoch) return; // 已被 stopBatchSend 取消，计数也已清零
        --m_pendingSingleSends;
        emit sendCommand(cmd);
    });
}

void CommandPanel::stopBatchSend()
{
    onBatchSendStopRequested();
    ++m_singleSendEpoch;
    m_pendingSingleSends = 0;
}

void CommandPanel::onBatchSendStopRequested()
{
    if (m_scheduler) m_scheduler->stop();
}

void CommandPanel::onBatchSendRequested(const QList<int> &rows, const QList<CommandItem> &commands, bool loop)
{
    if (commands.isEmpty() || rows.size() != commands.size()) return;
    m_scheduler->start(rows, commands, loop);
    m_commandTable->setBatchLooping(loop && m_scheduler->isActive());
}

void CommandPanel::refreshSetComboBox()
{
    // 重入保护：refresh → currentIndexChanged → 回写 → setsChanged → refresh 会无限递归
    if (m_updatingSets) return;
    m_updatingSets = true;

    // clear() 把 currentIndex 打回 -1、随后 addItem() 又变回 0，整段重建产生的都是
    // 伪变更。屏蔽信号保证"模型 → UI"单向流动：重建期间绝不回写模型。
    const QSignalBlocker blocker(m_setComboBox);

    const QUuid selectedId = m_currentSetId.isNull()
                                 ? m_setComboBox->currentData().toUuid()
                                 : m_currentSetId;

    m_setComboBox->clear();

    QList<CommandSet> sets = CommandManager::instance()->allSets();
    for (const auto &set : sets) {
        m_setComboBox->addItem(set.name, set.id.toString());
    }

    // 恢复选中
    int indexToSelect = -1;
    for (int i = 0; i < m_setComboBox->count(); ++i) {
        if (m_setComboBox->itemData(i).toUuid() == selectedId) {
            indexToSelect = i;
            break;
        }
    }
    // 原选中项可能已被删除（removeSet / undo），退回第一项
    if (indexToSelect < 0 && m_setComboBox->count() > 0) indexToSelect = 0;
    m_setComboBox->setCurrentIndex(indexToSelect);

    m_removeSetButton->setEnabled(m_setComboBox->count() > 1);

    // 下拉框的选中项可能已被外部改变（撤销/删除/导入/加载），把模型里的指令集灌回表格。
    // 表格只是模型的镜像，这一步只灌数据、绝不反向回写。
    const QUuid idToLoad = indexToSelect >= 0
                               ? m_setComboBox->itemData(indexToSelect).toUuid()
                               : QUuid();
    m_currentSetId = idToLoad;
    const CommandSet currentSet = idToLoad.isNull()
                                      ? CommandSet()
                                      : CommandManager::instance()->getSet(idToLoad);
    m_commandTable->setCommandSet(currentSet);
    m_commandTable->setMoveTargetSets(sets);

    m_updatingSets = false;
}

void CommandPanel::saveCurrentSet()
{
    if (m_currentSetId.isNull()) return;

    CommandSet set = m_commandTable->commandSet();
    set.id = m_currentSetId;

    // 保留原来的名称和备注
    CommandSet oldSet = CommandManager::instance()->getSet(m_currentSetId);
    set.name = oldSet.name;
    set.notes = oldSet.notes;

    // 行内编辑即时同步到管理器，不广播反向刷新。
    CommandManager::instance()->syncSet(m_currentSetId, set);
}

void CommandPanel::loadPreferences()
{
    if (!m_preferences) return;

    // 恢复过程中 setExpanded、换行、切分组都会联动 savePreferences。
    // 不抑制的话，面板从默认收起切到上次的展开时，会把还停在第一组的下拉框写回去，
    // 盖掉已经存过的分组（与发送区、监视区同一模式）。
    m_loading = true;

    CommandManager::instance()->load(m_preferences);

    // 先读再改。即便某次保存逃过 m_loading，写出去的也是上次的分组，不是第一组。
    const bool wrap = m_preferences->value(QStringLiteral("commandPanel/contentWrap"), false).toBool();
    const bool expanded = m_preferences->value(QStringLiteral("commandPanel/expanded"), false).toBool();
    const QString lastSetId = m_preferences->value(QStringLiteral("commandPanel/currentSet")).toString();

    if (!lastSetId.isEmpty()) {
        for (int i = 0; i < m_setComboBox->count(); ++i) {
            if (m_setComboBox->itemData(i).toString() == lastSetId) {
                m_setComboBox->setCurrentIndex(i);
                break;
            }
        }
    }

    // 没有这个键时收起。已经保存过的展开/收起原样恢复。
    setExpanded(expanded);

    // 没有记过时保持单行。记过的按上次的选择恢复。
    if (m_wrapAction && m_wrapAction->isChecked() != wrap)
        m_wrapAction->setChecked(wrap);

    m_loading = false;
}

void CommandPanel::savePreferences()
{
    if (!m_preferences || m_loading) return;

    CommandManager::instance()->save(m_preferences);

    // 保存展开状态
    m_preferences->setValue("commandPanel/expanded", m_expanded);

    // 保存当前选中的指令集
    m_preferences->setValue("commandPanel/currentSet",
                            m_setComboBox->currentData().toString());
    if (m_wrapAction)
        m_preferences->setValue(QStringLiteral("commandPanel/contentWrap"), m_wrapAction->isChecked());
}
