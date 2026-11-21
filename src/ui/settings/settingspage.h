#ifndef SETTINGSPAGE_H
#define SETTINGSPAGE_H

#include "ui/common/payloadcodec.h"
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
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
    // 确定时、任何一页 commit() 之前询问一次：返回 false 就整体不提交、窗口不关闭。
    // 页面可以在这里弹确认并把自己的控件拨回；canCommit() 是纯判断，做不了这件事。
    virtual bool confirmCommit() { return true; }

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

// 「文本编码」一行：标签 + UTF-8 / GBK / ASCII 下拉，数据显示页与发送页共用。
inline QComboBox *addTextFormatRow(QVBoxLayout *layout, QWidget *page, const QString &objectName)
{
    auto *row = new QHBoxLayout;
    row->setSpacing(10);
    auto *label = new QLabel(QObject::tr("文本编码"), page);
    auto *combo = new QComboBox(page);
    combo->setObjectName(objectName);
    for (const auto format : {PayloadCodec::Format::Utf8, PayloadCodec::Format::Gbk,
             PayloadCodec::Format::Ascii})
        combo->addItem(PayloadCodec::formatName(format), static_cast<int>(format));
    label->setBuddy(combo);
    row->addWidget(label);
    row->addWidget(combo);
    row->addStretch(1);
    layout->addLayout(row);
    return combo;
}

// 下拉里当前选中的文本编码。
inline PayloadCodec::Format textFormatOf(const QComboBox *combo)
{
    return static_cast<PayloadCodec::Format>(combo->currentData().toInt());
}

// 让下拉显示 format，不触发 currentIndexChanged（预览已经由调用方做过）。
inline void showTextFormat(QComboBox *combo, PayloadCodec::Format format)
{
    const QSignalBlocker blocker(combo);
    combo->setCurrentIndex(combo->findData(static_cast<int>(format)));
}

#endif
