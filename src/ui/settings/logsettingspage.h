#ifndef LOGSETTINGSPAGE_H
#define LOGSETTINGSPAGE_H

#include "settingspage.h"

#include <QPointer>

class QAction;
class QCheckBox;
class QLabel;
class QPushButton;
class TrafficPanel;

// 日志：是否记录到文件、日志放在哪个目录。与别的页不同，这里的改动都暂存到「确定」：
// 换目录和开记录会立刻新建文件，预览一次又还原会留下多余的日志文件。
class LogSettingsPage final : public SettingsPage
{
    Q_OBJECT
public:
    LogSettingsPage(TrafficPanel *traffic, QAction *record, QAction *openLog, QWidget *parent = nullptr);
    QString title() const override;
    void capture() override;
    void revert() override;
    void commit() override;
    void restoreDefaults() override;

    // 待定的目录：确定后才交给面板。「恢复默认」与「指定目录」互斥，后设的为准。
    void setPendingDirectory(const QString &dir);
    void setPendingDefaultDirectory();

private:
    void refreshLocation();

    QPointer<TrafficPanel> m_traffic;
    QPointer<QAction> m_record;
    QPointer<QAction> m_openLog;
    QCheckBox *m_recordBox = nullptr;
    QLabel *m_location = nullptr;
    QPushButton *m_openButton = nullptr;
    bool m_recordInitial = false;
    QString m_pendingDir;
    bool m_pendingDefault = false;
};

#endif
