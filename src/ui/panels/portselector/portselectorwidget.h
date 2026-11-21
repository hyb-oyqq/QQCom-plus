#ifndef PORTSELECTORWIDGET_H
#define PORTSELECTORWIDGET_H

#include <QIcon>
#include <QWidget>
#include <QSet>
#include "domain/portdraft.h"
#include "domain/serialportdescriptor.h"

class QBoxLayout;
class QCheckBox;
class QComboBox;
class QEvent;
class QLineEdit;
class QLabel;
class QPushButton;
class QShowEvent;
class QSpinBox;
class QStackedWidget;
class QToolButton;

// 端点标识与草稿摘要的格式化在 ui/common/endpointformat.h；
// 下拉框内容自适应在 ui/common/combometrics.h，面板间共用，不必 include 本控件。

// One endpoint per horizontal row: badge, type, inline parameters, state and action.
class PortSelectorWidget : public QWidget
{
    Q_OBJECT
public:
    explicit PortSelectorWidget(QWidget *parent = nullptr);
    void setDraft(const PortDraft &draft);
    PortDraft draft() const;
    bool hasValidConfiguration() const { return m_validationError.isEmpty(); }
    QString validationError() const { return m_validationError; }
    void setEndpointLabel(const QString &label);
    // Set once a transport reports its state; the action button reflects it.
    // 打开期间锁定类型与参数，避免"边连边改"造成配置与运行态不一致。
    // connecting 只属于还在拨号的客户端：按钮改成「正在连接」，颜色仍是未打开的蓝。
    void setConnectionOpen(bool open, bool connecting = false);
    // 打开失败或异常断开后正在等待重新打开。按钮文案是「等待中」，点下去取消本次等待。
    void setRecovering(bool recovering);
    // 点了监听/连接/绑定却没打开。原因写在这一行下面，直到打开成功或用户改了参数。
    // 纯数据不把错误画进数据区，按钮文字也不会变，所以这条必须自己可见。
    void setOpenFailure(const QString &text);
    void setSerialPorts(const QList<SerialPortDescriptor> &ports);
    void setAddressHistory(const QStringList &remote, const QStringList &local);
    void commitAddressHistory();
    // TCP 服务器显示已连接客户端；UDP 显示本次打开期间观察到的数据报来源。
    void setPeerList(const QStringList &peers);
    // 组帧改动能不能下发。连接参数仍要断开再连，不经过这里。
    // 空结束符只存在于正在输入的半截 HEX，运行中的规则不能换成它。
    bool canApplyFraming() const;
    // 精简排法：标签放到字段上方，徽章、自动恢复、接收组帧收起，打开按钮放大。
    // 只改呈现，不动草稿；回到 false 即恢复专家排法。
    void setSimplePresentation(bool simple);
    bool simplePresentation() const { return m_simple; }

signals:
    void configurationChanged();
    // 用户修改参数；自动设备扫描和载入草稿不代表已查看告警。
    void configurationEdited();
    void addressCommitted(const QString &address, bool localAddress);
    // 动作按钮被点击：打开/关闭/取消连接都发这一个信号，方向由上层根据
    // 运行状态决定——控件自己不持有通信状态机。
    void actionRequested();

protected:
    void showEvent(QShowEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    void applyBusyState();
    void syncAutoRecover(); // TCP 服务器不提供自动恢复，其余类型显示勾选
    void notifyChange();
    void updateValidation();
    void updateActionLabels();
    void updateAdvancedToggle();
    void refreshThemeIcons();
    void applyLabelColumns(); // 前导/尾部标签列按最宽者定宽（精简时取消）
    void fitHuggingFields(); // 波特率、端口按当前文字收宽度
    void unifyParameterHeights(); // 下拉框和数字框同高，切换类型时行高和顶缘不变
    void selectSerialPort(const QString &portName);
    void selectBindAddress(const QString &key, const QString &address);
    void rememberAddress(const QString &key);
    QComboBox *addAddress(const QString &key, bool allowHostName = false);
    QComboBox *addBindAddress(const QString &key);
    QComboBox *addChoice(const QString &key, const QStringList &items, bool editable = false);
    QSpinBox *addNumber(const QString &key, int minimum, int maximum);
    QWidget *buildFramingRow(); // 接收组帧：与端点类型无关，挂在高级参数区底部
    void syncFramingControls(); // 模式联动：只有结束符模式需要结束符输入
    void applyFramingToDraft(PortDraft &draft) const;
    void commitFramingChange(); // 连接中的组帧改动：不完整则弹窗并退回，完整才广播
    QComboBox *m_framingMode = nullptr;
    QCheckBox *m_framingEnabled = nullptr;
    QLineEdit *m_framingDelimiter = nullptr;
    QLabel *m_framingIdleLabel = nullptr;
    QLabel *m_framingIdleUnit = nullptr; // "ms" 单位标签：单位在框外，输入框只放数字
    QSpinBox *m_framingIdle = nullptr;
    QLabel *m_framingThresholdLabel = nullptr;
    QLabel *m_framingThresholdUnit = nullptr; // "字节" 单位标签：同上，跟随兜底设置一起置灰
    QSpinBox *m_framingThreshold = nullptr;
    QCheckBox *m_autoRecover = nullptr;
    QWidget *m_framingPanel = nullptr;
    // 每对「标签 + 字段」装在一个无边距的格子里：专家横排，精简竖排（标签在上）。
    struct Caption
    {
        QLabel *label = nullptr;
        QBoxLayout *cell = nullptr;
        QString expertText;
        QString simpleText; // 非空：精简时换用这行字（例如 ":" 前缀换成「监听端口」）
        Qt::Alignment expertAlignment;
        bool simpleOnly = false; // 只在精简时显示的标签（类型框的「类型」）
    };
    QList<Caption> m_captions;
    QList<QLabel *> m_leadLabels;
    QList<QLabel *> m_trailLabels;
    int m_leadWidth = -1; // 构造时量出的两列标签宽度
    int m_trailWidth = -1;
    bool m_simple = false;
    QCheckBox *m_framingKeepBoundary = nullptr;
    QCheckBox *m_framingLogHints = nullptr;
    QLabel *m_framingHint = nullptr; // 当前组帧方式的一行说明
    ReceiveFraming::Mode m_framingRememberedMode = ReceiveFraming::IdleTimeout;
    ReceiveFraming m_appliedFraming; // 最近一次能下发的组帧。连接中拒绝空结束符时退回这里。
    PortDraft m_draft;
    bool m_loading = false;
    bool m_initialised = false;
    QLabel *m_badge;
    QComboBox *m_type;
    QStackedWidget *m_pages;
    QStackedWidget *m_advancedPages;
    QWidget *m_advancedPanel;
    QToolButton *m_advanced;
    QIcon m_advancedIconIdle;
    QIcon m_advancedIconActive;
    QPushButton *m_action;
    QLabel *m_openFailure = nullptr; // 打开失败原因，平时隐藏
    bool m_open = false;
    bool m_connecting = false;
    bool m_recovering = false;
    QString m_validationError;
    // 上次校验的错误字段：自动展开只响应"新出现"的错误，程序化载入的遗留错误不展开。
    QSet<QWidget *> m_lastInvalid;
    QMap<QString, QWidget *> m_fields;
    QComboBox *m_serialPorts;
    QList<SerialPortDescriptor> m_availablePorts;
    bool m_serialScanComplete = false;
    QSet<QString> m_editedAddresses;
    QLabel *m_peerHint = nullptr; // TCP 服务器高级参数页的客户端提示行
    QLabel *m_udpPeerHint = nullptr; // UDP 高级参数页的已发现来源提示行
};

#endif
