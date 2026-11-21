#ifndef SENDPANEL_H
#define SENDPANEL_H

#include <QWidget>
#include <QJsonObject>
#include "ui/common/payloadcodec.h"
#include "domain/portdraft.h"
#include "domain/trafficmessage.h"

class QAction;
class QCheckBox;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class PreferencesStore;
class EndpointRuntime;
class FileTransferWidget;
class QPushButton;
class QResizeEvent;
class QShowEvent;
class QSpinBox;
class QTabWidget;
class QTimer;

// 单个发送区：目标是 A、B 两个可同时选中的开关，都选中就发到两端。
// 正文高度跟文件收发页对齐，三页一样高，切换标签时发送区不再跳。
// 格式、末尾、定时、目标、发送收在右侧：三行同高、行距相等，
// 首行贴着正文上沿，末行与字节预览同一高度。格式列表与数据显示区共用 PayloadCodec。
// 发送内容经 PayloadCodec 严格解析后整体发出；目标端点的连接状态由组合根注入。
class SendPanel : public QWidget
{
    Q_OBJECT
public:
    explicit SendPanel(QWidget *parent = nullptr);
    void setPorts(const QList<PortDraft> &ports);
    // 端点连接状态：发送按钮只在"选中目标里有已连接的"时可用。
    void setEndpointOpen(int index, bool open);
    void setPayload(const QByteArray &bytes);
    // 组合根注入的偏好存储：编码格式、行尾和手动输入框在会话间保持用户上次的选择。
    void setPreferences(PreferencesStore *store);
    // 当前发送格式（发送区格式下拉的值）。
    PayloadCodec::Format sendFormat() const;
    void setSendFormat(PayloadCodec::Format format);
    // 「文本编码」：UTF-8 / GBK / ASCII 之一，发送 HEX 等格式时也保留用户上次的文本格式。
    // 规则与 TrafficPanel::textFormat 相同；持久化键 send/textFormat。
    PayloadCodec::Format textFormat() const { return m_textFormat; }
    void setTextFormat(PayloadCodec::Format format);
    ~SendPanel() override;
    void setRuntime(EndpointRuntime *runtime);
    void handleRawDataReceived(int index, const Traffic::Source &source, const QByteArray &payload);
    // 三个标签页里最高的那一页。高度不跟当前页走，切换时分栏不用重分配。
    // 精简呈现下页签栏藏起，只算手动发送页。
    int preferredHeight() const;
    // 精简呈现（专家模式关闭）：发送区只留手动发送。格式、目标 A/B、页签栏藏起，目标固定 A；
    // 中间一列是上下撑开的「发  送」「清  空」，右侧一列是定时、「HEX 发送」、末尾、回车发送。
    // 进入时记住当前目标与停留的页签，回到专家时恢复（只在内存里，目标本来就不持久化）。
    // restoreExpertSelection 只对回到专家有意义：为假时（定时发送或快捷指令正在跑，或由 B 打开引起的
    // 自动切换）保持目标 A、停在手动页并丢掉记忆，免得正在跑的发送中途改了去向。由 MainWindow 判断。
    // 控件值与已保存的偏好都不动，可以先于 setPreferences 调用。
    void setSimplePresentation(bool simple, bool restoreExpertSelection = true);
    bool simplePresentation() const { return m_simple; }
    // 运行态：精简模式切换前要知道"还有什么在跑"，并能让它们停下。
    bool isRepeating() const;
    // 取消勾选定时发送（等同用户取消勾选）；没在定时发送时无动作。
    void stopRepeat();
    // 停止进行中的文件发送或接收；空闲时无动作。
    void stopFileTransfer();
    // 按位设置发送目标：位 1 = A，位 2 = B。空掩码被忽略（至少留一个目标）；B 不可选（缺 B）时落回 A。
    void setTargetMask(int mask);
    // 「回车发送成功后清空输入框」：设置窗口「发送」页绑定它，持久化键 send/clearOnEnter。
    QAction *clearOnEnterAction() const { return m_clearOnEnter; }

    // 发送目标的**唯一来源**：位 1 = A，位 2 = B（都选中 = 3）。
    // 旁路发送（指令面板的单点 / 批量发送）必须取它，不得自己另定一套目标规则——
    // 否则会出现"同一条指令，手点「发送」能到 B，快捷按钮却发去了 A"。
    int targetMask() const;
    QJsonObject automationState() const;
    bool fileTransferBusy() const;
    // 旁路发送入口：把一段**已经准备好的原始字节**按发送区当前选中的目标发出去。
    // 存在意义是让指令面板与手点「发送」共用同一条路（同一个 sendRequested 信号、
    // 同一套目标规则、同一个发送来源标记），而不是自己也去调一次 runtime——
    // 早先指令面板直接 invokeMethod(runtime, "write")，而 EndpointRuntime **没有
    // write 这个槽**，于是"快捷面板点了没反应"，且没有任何报错。
    // 不做"按钮可用"这道 UI 闸：目标端口没开时应当产生一条可见的失败记录，
    // 而不是静默什么都不做（反馈比沉默重要）。
    void deliverPayload(const QByteArray &payload);

signals:
    // payload 已按当前格式/末尾解析为原始字节；targetMask 位 1/2 表示 A/B。
    // 定时发送的每一拍也走同一个信号，路径与手动发送完全一致。
    // scheduled 参数表示是否为定时发送（false 为手动发送）
    void sendRequested(const QByteArray &payload, int targetMask, bool scheduled = false);
    void preferredHeightChanged(int height);
    // 发送格式变了（下拉选择、setSendFormat 或 setPayload 切到 HEX）。
    void sendFormatChanged(PayloadCodec::Format format);

private:
    void updatePreview();
    // 手动发送页的两套排法：同一批控件，换一个布局重新摆。专家排法是原有布局的原样搬出。
    void buildExpertManualLayout();
    void buildSimpleManualLayout();
    void syncSimpleHexSend();
    void updateTargets();
    void updateSendAvailability();
    // 目标 A、B 同宽。格式与末尾同宽。间隔按当前文字收紧，位数变了再加宽。
    // 这些控件和发送按钮共用一个高度；发送按钮只在宽度上伸展。
    void unifyActionWidths();
    void fitIntervalWidth();
    // 手动发送页的正文跟着文件页的 sizeHint 长高或缩短，三页一样高。
    void syncManualToFilePages();
    void issueSend(bool scheduled = false);
    void updateEnterToSendHint();
    void loadPreferences();
    void savePreferences();
    bool eventFilter(QObject *watched, QEvent *event) override;

protected:
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;

    QList<PortDraft> m_ports;
    QPushButton *m_targetA;
    QPushButton *m_targetB;
    QWidget *m_manualPage = nullptr;
    QWidget *m_previewHost = nullptr;
    QLabel *m_formatLabel = nullptr;
    QLabel *m_suffixLabel = nullptr;
    // 精简排法独有的两个控件：专家下不进任何布局、不可见。
    QPushButton *m_simpleClear = nullptr;
    QCheckBox *m_simpleHexSend = nullptr;
    bool m_simple = false;
    int m_expertTargetMask = 1;
    int m_expertTabIndex = 0;
    QComboBox *m_format;
    PayloadCodec::Format m_textFormat = PayloadCodec::Format::Utf8;
    QComboBox *m_suffix;
    QPlainTextEdit *m_editor;
    QLabel *m_enterHint = nullptr;
    QLabel *m_preview;
    bool m_previewError = false;
    QPushButton *m_sendButton;
    // 回车发送是与 A/B 同一类的可切换按钮。
    // 回车清空只是命令，界面在设置窗口：关掉回车发送时置灰，勾选状态仍保留。
    QPushButton *m_enterToSend = nullptr;
    QAction *m_clearOnEnter = nullptr;
    QCheckBox *m_repeat;
    QSpinBox *m_interval;
    QTimer *m_repeatTimer;
    QTabWidget *m_tabs = nullptr;
    FileTransferWidget *m_fileTransfer = nullptr;
    bool m_openFlags[2] = {false, false};
    bool m_payloadValid = false;
    QByteArray m_payloadBytes;
    PreferencesStore *m_preferences = nullptr;
    bool m_loading = false; // 加载偏好期间联动触发的保存要抑制，与 TrafficPanel 同一模式
    bool m_syncingHeight = false;
    int m_appliedHeight = 0;
};

#endif
