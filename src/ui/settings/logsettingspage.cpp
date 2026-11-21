#include "logsettingspage.h"
#include "ui/common/styledialogs.h"
#include "ui/panels/traffic/trafficpanel.h"

#include <QAction>
#include <QCheckBox>
#include <QDir>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>

LogSettingsPage::LogSettingsPage(TrafficPanel *traffic, QAction *record, QAction *openLog, QWidget *parent)
    : SettingsPage(parent), m_traffic(traffic), m_record(record), m_openLog(openLog)
{
    setObjectName(QStringLiteral("settingsPageLog"));
    auto *layout = settingsPageLayout(this);

    m_recordBox = new QCheckBox(tr("记录到文件"), this);
    m_recordBox->setObjectName(QStringLiteral("settingsRecord"));
    layout->addWidget(m_recordBox);

    auto *caption = new QLabel(tr("日志位置"), this);
    layout->addWidget(caption);
    m_location = new QLabel(this);
    m_location->setObjectName(QStringLiteral("settingsLogLocation"));
    m_location->setWordWrap(true);
    m_location->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_location);

    auto *buttons = new QHBoxLayout;
    auto *choose = new QPushButton(tr("更改位置…"), this);
    choose->setObjectName(QStringLiteral("settingsChooseLogDirectory"));
    auto *reset = new QPushButton(tr("恢复默认位置"), this);
    reset->setObjectName(QStringLiteral("settingsResetLogDirectory"));
    m_openButton = new QPushButton(tr("打开当前日志"), this);
    m_openButton->setObjectName(QStringLiteral("settingsOpenCurrentLog"));
    for (auto *button : {choose, reset, m_openButton}) {
        button->setAutoDefault(false);
        buttons->addWidget(button);
    }
    buttons->addStretch(1);
    layout->addLayout(buttons);
    layout->addStretch(1);

    connect(choose, &QPushButton::clicked, this, [this] {
        const QString start = m_pendingDir.isEmpty() && m_traffic ? m_traffic->logDirectory() : m_pendingDir;
        const QString dir = StyleDialogs::getExistingDirectory(this, tr("日志位置"), start);
        if (!dir.isEmpty()) setPendingDirectory(dir);
    });
    connect(reset, &QPushButton::clicked, this, &LogSettingsPage::setPendingDefaultDirectory);
    // 「打开当前日志」是即时动作，不暂存；可用状态跟着面板命令走。
    connect(m_openButton, &QPushButton::clicked, this, [this] {
        if (m_openLog) m_openLog->trigger();
    });
    if (m_openLog) {
        const auto syncOpen = [this] { m_openButton->setEnabled(m_openLog && m_openLog->isEnabled()); };
        syncOpen();
        connect(m_openLog, &QAction::changed, this, syncOpen);
    } else {
        m_openButton->setEnabled(false);
    }
}

QString LogSettingsPage::title() const { return tr("日志"); }

void LogSettingsPage::capture()
{
    m_recordInitial = m_record && m_record->isChecked();
    m_recordBox->setChecked(m_recordInitial);
    m_pendingDir.clear();
    m_pendingDefault = false;
    refreshLocation();
}

void LogSettingsPage::revert()
{
    // 全部暂存，没有预览出去的东西，只需丢掉待定值。
    m_pendingDir.clear();
    m_pendingDefault = false;
    refreshLocation();
}

void LogSettingsPage::commit()
{
    // 一般先换位置再开记录：同时改两项时，新文件直接建在新目录，不在旧目录留一个空文件。
    // 反过来关记录时要先关：记录开着时换目录会立刻在新目录建一个只有表头的文件。
    const bool recordChanged = m_record && m_recordBox->isChecked() != m_recordInitial;
    const bool turningOff = recordChanged && !m_recordBox->isChecked();
    if (turningOff) m_record->setChecked(false);
    if (m_traffic) {
        if (m_pendingDefault) {
            m_traffic->resetLogDirectory();
        } else if (!m_pendingDir.isEmpty()
                   && QDir::cleanPath(m_pendingDir).compare(
                          QDir::cleanPath(m_traffic->logDirectory()), Qt::CaseInsensitive) != 0) {
            m_traffic->setLogDirectory(m_pendingDir);
        }
    }
    if (recordChanged && !turningOff) m_record->setChecked(true);
    m_pendingDir.clear();
    m_pendingDefault = false;
    m_recordInitial = m_record && m_record->isChecked();
    refreshLocation();
}

void LogSettingsPage::restoreDefaults()
{
    // 默认：不记录，日志放回程序目录下的 log 文件夹。仍然只是暂存。
    m_recordBox->setChecked(false);
    setPendingDefaultDirectory();
}

void LogSettingsPage::setPendingDirectory(const QString &dir)
{
    m_pendingDefault = false;
    m_pendingDir = dir;
    refreshLocation();
}

void LogSettingsPage::setPendingDefaultDirectory()
{
    m_pendingDir.clear();
    m_pendingDefault = true;
    refreshLocation();
}

void LogSettingsPage::refreshLocation()
{
    if (m_pendingDefault) {
        m_location->setText(tr("程序目录下的 log 文件夹（确定后生效）"));
    } else if (!m_pendingDir.isEmpty()) {
        m_location->setText(tr("%1（确定后生效）").arg(QDir::toNativeSeparators(m_pendingDir)));
    } else {
        m_location->setText(m_traffic ? QDir::toNativeSeparators(m_traffic->logDirectory()) : QString());
    }
}
