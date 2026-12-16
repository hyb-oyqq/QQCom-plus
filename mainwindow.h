#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QIcon>
#include <QPointer>
#include <QSet>
#include <QJsonObject>
#include <functional>
#include "domain/trafficmessage.h"
#include "ui/appearance/appearancesettings.h"
#include "ui/settings/settingsdialog.h"
#include "ui/panels/portselector/portselectorwidget.h"
#include "transport/transporttypes.h"
#include "update/updateroute.h"

class QEvent;
class QFrame;
class QLabel;
class QHideEvent;
class QPaintEvent;
class QResizeEvent;
class QShowEvent;
class QTimer;
class QSplitter;
class QAction;
class QToolButton;
class QThread;
class Backdrop;
class EndpointRuntime;
class EndpointAlertState;
class PortDiscoveryService;
class PreferencesStore;
class RouteEditorWidget;
class SendPanel;
class TrafficPanel;
class CommandPanel;
class LocalControlServer;
class ModeSwitch;
struct CommandItem;

QT_BEGIN_NAMESPACE
namespace Ui {
class MainWindow;
}
QT_END_NAMESPACE

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow();
    // 程序入口在加载样式表、构造窗口之前调用一次：按窗口保存配色的同一份配置钉住亮色或暗色，
    // 避免先按系统配色建出整个窗口，再整份换一次样式表。
    static void restoreSavedColorScheme();
    void loadExample();
    void showRoutes();
    // --auto-open（压测/QA 专用，test-only）：把端点 A 的草稿替换为命令行给定配置，
    // 并触发与"打开 A"按钮完全相同的 open 路径——打开失败弹窗、Error 行、状态行等
    // 需求 3 的行为照常生效。仅由 main() 在构造并 show 之后调用一次。
    void autoOpenEndpoint(const PortDraft &draft);
    // 压测探针对账用的会话累计值：接收记录条数（含示例）与 RX 原始字节数。
    quint64 sessionRecordCount() const;
    qint64 sessionRxBytes() const;
    QJsonObject executeAutomationTool(const QString &name, const QJsonObject &arguments);
    // 状态栏里的临时提示：单独占一格，到时清空。不覆盖 A/B 连接状态，也不动统计。
    // 空文本会把这一格藏起来。alert 为真时这条用错误色，避免和旁边的灰色状态混在一起。
    //
    // 不要改用 QStatusBar::showMessage()：它会把所有 addWidget() 挂上的普通部件一并隐藏
    // （permanent widget 才不受影响）。整条状态栏都是 addWidget，一条临时消息就会让
    // RX/TX/条数/桥接整行消失，反复出错时计时器一直被重置，看起来像统计数据丢了。
    // detail 非空时作为悬停全文。底部只显示 text，避免长句被裁。
    void showStatusNote(const QString &text, int ms, bool alert = false, const QString &detail = {});
    // 偏好存储（更新线路等设置的读取入口）。构造完成后恒不为空。
    PreferencesStore *preferencesStore() const { return m_preferences; }
    // 设置窗口：已开着就切页并带到前面，保留未确定的预览改动；否则新建（窗口模态，非阻塞）。
    SettingsDialog *openSettings(SettingsDialog::Page page = SettingsDialog::General);
    // 更新服务是否接上了（组合根在 Windows 正常运行时设置）。决定设置里「立即检查」「一键测速」可否点。
    void setUpdatesAvailable(bool available);
    // 一次检查完成：记下时间与结果，设置窗口开着就刷新「上次检查」。
    void recordUpdateCheck(const QString &summary);
    // 一键测速的单项结果与整轮结束转给开着的设置窗口；窗口没开就丢弃。
    void showSourceProbeResult(const QString &prefix, bool ok, int elapsedMs, const QString &message);
    void finishSourceProbes();
    // 当前界面模式：专家是全功能界面，否则是精简界面（界面上叫「普通模式」）。
    bool isExpertMode() const { return m_expertMode; }
    // 用户发起的切换入口（状态栏开关）。去精简前先走 confirmLeaveExpertMode，可以被拒绝，返回是否已切换。
    bool requestExpertMode(bool expert);
    // 落实模式：记下状态与偏好、对齐状态栏开关并发出 expertModeChanged。不再询问；
    // 去精简时先停掉精简下看不到、仍在运行的功能（见 hiddenFeaturesInUse），并收起展开着的扩展区；
    // 是这次切换收起的，回专家时再展开（见 followModeWithExtension）。
    // 回专家时只有 userSwitch 且发送区空闲（没有定时发送、没有快捷指令在发）才恢复原来的发送目标与页签；
    // 否则目标留在 A、页签留在手动页，正在跑的发送不会中途换去向。B 打开引起的自动切换传 false。
    void applyExpertMode(bool expert, bool userSwitch = true);
    // 精简模式下看不到、却仍在运行的功能，每项一个文案，顺序固定。空表示可以直接切。
    QStringList hiddenFeaturesInUse() const;
    // 去精简前的确认：没有在用的隐藏功能就直接通过，否则问用户（默认模态对话框）。
    bool confirmLeaveExpertMode();
    // 测试钩子：替换默认的确认对话框；传空函数恢复默认。
    void setLeaveExpertConfirmation(std::function<bool(const QStringList &)> confirm);
    // 套用外观（主色、背景图与面板效果），只预览、不写偏好。背景图读不出来时按无图处理，
    // 样式表随之保持没有背景图时的样子。构造时按已保存的偏好套用一次。
    void applyAppearance(const Appearance::Settings &settings);
    Appearance::Settings appearance() const;
    // 设置窗口「确定」：背景图不在配置目录里就先复制进去（失败返回 false，*error 给出原因），
    // 再写 appearance/* 偏好、套用，并清掉不再被引用的旧背景图。backgroundChanged 为假（图与打开
    // 设置窗口时相同）时不复制、不写 appearance/background、不清理文件，只写其余几项。
    bool commitAppearance(const Appearance::Settings &settings, bool backgroundChanged, QString *error);
    // 背景图的运行时状态（铺好的图、模糊图与玻璃面板名单）。构造完成后恒不为空。
    Backdrop *backdrop() const { return m_backdrop; }

signals:
    void expertModeChanged(bool expert);
    // 按已保存的线路检查（设置窗口之外的入口用）。
    void updateCheckRequested();
    // 设置窗口「立即检查」：按更新页上暂存、尚未「确定」的线路、规范化前缀和代理检查这一次，不写偏好。
    void updateCheckRequestedWith(const QString &routeKey, const QString &mirrorPrefix, const UpdateProxy &proxy);
    // 设置窗口「一键测速」：要测的前缀（空串是直连）、单项超时与页面上暂存的代理。
    void speedTestRequested(const QStringList &prefixes, int timeoutMs, const UpdateProxy &proxy);

protected:
    // 轮询只在窗口真实显示时运行；离屏实例（快照、自动化测试）不扫描硬件。
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    // 窗口缩放会让水平分栏重新分配两块宽度：展开态下把结果记进快照，
    // 收起时才有一个"用户认可的宽度"可依（见 m_expandedColumnWidth 的说明）。
    void resizeEvent(QResizeEvent *event) override;
    // 不设内容下限：用户要把窗口拖到比面板更小，布局报出的 minimumSizeHint 不能再当成地板。
    QSize minimumSizeHint() const override;
    // 布局请求之后若下限被写回，立刻清掉。拖边框看的是这一刻的 minimumSize。
    bool event(QEvent *event) override;
    // 统计标签的单项清零，以及未确认提醒期间的窗口内输入确认。
    bool eventFilter(QObject *watched, QEvent *event) override;
    // 退出时把窗口几何（大小 + 位置 + 最大化状态）落盘，下次启动恢复。
    void closeEvent(QCloseEvent *event) override;
    // 背景图铺在整个窗口或端口栏时在这里画；没有图（或只铺数据区）时第一行就返回，不多画一笔。
    void paintEvent(QPaintEvent *event) override;

private:
    QToolButton *setupAutomation(QWidget *parent);
    QJsonObject automationState() const;
    void refreshEndpoints();
    void restoreEndpointDrafts(PreferencesStore *preferences);
    // 恢复上次的窗口几何。**首次 showEvent 时调用一次**，不能在构造末尾：
    // 窗口框架要到首次显示才建立，构造期恢复会因为框架还没算而差出一整条标题栏。
    void restoreWindowState();
    void fitSendPane(int height);
    void saveEndpointDrafts();
    void toggleEndpoint(int index);
    void recoverEndpoints();
    void handleEndpointState(int index, int state, const QString &detail);
    void handleEndpointPeers(int index, const QStringList &peers);
    void handleMessage(const Traffic::Message &message);
    void updateEndpointAlerts();
    void acknowledgeEndpointAlerts();
    void requestAlertAttention();
    void stopAlertAttention();
    void updateEndpointStatus();
    // 清掉窗口最小尺寸，并禁止布局把内容下限写回去。
    void releaseWindowSizeFloor();
    // 状态栏「置顶」：切换 WindowStaysOnTopHint，并记入 preferences。
    void setStayOnTop(bool on);
    // 状态栏「外观」：亮色、暗色或跟随系统。persist 为真时记入 preferences。
    void setColorScheme(const QString &key, bool persist);
    // 把"展开态下两块内容的宽度"记进快照。收起指令面板时唯一的依据——信号到达时
    // 面板已被压成 0 宽、分栏也已重分配，那时再读几何拿到的是错误值。
    // 由 showEvent / resizeEvent / splitterMoved / 切换前一刻共同维护。
    void recordExpandedGeometry();
    // 扩展区折叠后把它移出横向分栏。分栏里只剩左列时，左右拖动条不存在，也不占宽度。
    void syncExtensionPanel(bool expanded);
    void updateRateLabels();
    // 按模式切换界面：精简时藏起 B 端、桥接、B 的连接片和 CLI 入口，三个面板换精简呈现；专家时全部恢复。
    void applyModeLayout(bool expert, bool restoreSendSelection = true);
    // 停掉精简下看不到的运行中功能：发往 B 的定时发送、发往 B 的快捷指令发送、文件收发、桥接、B 端。
    // 必须在切界面之前调用：进精简会把发送目标改成 A，晚了会让发往 B 的定时发送悄悄改发 A。
    void stopHiddenFeatures();
    // 默认的确认对话框：列出 items，返回是否「停止并切换」。
    bool askLeaveExpertMode(const QStringList &items);
    // 扩展区跟着模式走，只在模式真的变了的那一下调用：去精简时收起展开着的面板并记下；
    // 回专家时，是上一次切换收起的、其间用户又没自己点过「扩展」，就原样展开。启动时不调用，保存的状态照旧。
    void followModeWithExtension(bool expert);
    // 记下「扩展区是切到精简时被收起的」，并写进偏好（为假时删键），重启后回专家仍能展开。
    void setExtensionCollapsedBySimple(bool collapsed);
    void updateByteCounters();
    void resetByteCounter(const QString &counter);
    void handleCommandSend(const CommandItem &command);

    Ui::MainWindow *ui;
    LocalControlServer *m_controlServer = nullptr;
    bool m_automationPending[2] = {};
    QList<SerialPortDescriptor> m_automationPorts;
    PreferencesStore *m_preferences = nullptr; // 端点草稿持久化（面板各有自己的注入通道）
    QList<PortDraft> m_ports;
    QList<PortSelectorWidget *> m_selectors;
    QTimer *m_autoRefresh;
    QTimer *m_recoverTimer = nullptr;
    QSplitter *m_dataSplitter;
    QSplitter *m_horizontalSplitter = nullptr;  // 水平分割器：左侧数据区，右侧指令面板
    bool m_dataRatioApplied = false;
    // 窗口几何只在首次显示时恢复一次（见 showEvent 说明）。
    bool m_windowStateRestored = false;
    // 指令面板**展开时**两块内容的宽度快照。
    //
    // 必须在展开态下记，事后再问分栏是问不到的：`CommandPanel::setExpanded()` 会先
    // 把面板 `setMaximumWidth(0)`、再 emit expandedChanged，等信号到达时面板宽度
    // 已经是 0、分栏也已把空出来的空间分给了数据区——此时读 sizes[0] 拿到的是
    // "已经变宽之后"的值，用它去算目标窗口宽度只会把错误固化下来。
    // 记录点：用户拖分栏（splitterMoved）与窗口缩放（resizeEvent），两者都会让分栏重分配。
    // **这两个宽度是"左侧列"的宽度**（端口条 + 数据区），因为分栏的两个 child 就是
    // 左列与指令面板——不是单指数据区。
    int m_expandedColumnWidth = 0;
    int m_expandedPanelWidth = 0;
    // 分栏手柄**实际占掉**的宽度：由 `splitterWidth - 两块之和` 反推而来，不用
    // `QSplitter::handleWidth()`——那个报的是样式默认值（本机 10），而 QSS 把横向手柄
    // 画成 4px，实际只吃掉 4px。信 handleWidth() 会让每次展开把窗口多撑 6px（实测 1849→1855）。
    int m_expandedHandle = 0;
    // 左侧数据区容器。宽度下限只作测量，不挂到控件上。
    QWidget *m_dataArea = nullptr;
    // 左侧列 = 端口条 + 数据区（水平分栏的左半）。分栏的两个 child 是"左列"与"指令面板"，
    // 所以分栏的 sizes[0] 是**左列**宽度，不是数据区宽度（见 m_expandedColumnWidth）。
    QWidget *m_leftColumn = nullptr;
    // 数据区内容铺开时的宽度（布局 minimumSizeHint）。只给「展开指令面板」当首选宽度，
    // 不再写成窗口或分栏的硬下限——用户要能把窗口拖得比内容更窄。
    int m_trafficMinimumWidth = 0;
    // 左侧列内容铺开时的宽度（端口条与数据区各自下限的较大者）。展开面板时，
    // 若还没有用户拖过的宽度快照，用它当左列的起步宽度。不是窗口最小宽度。
    int m_leftColumnMinimumWidth = 0;
    RouteEditorWidget *m_bridge;
    // 以下几块只在专家模式出现（精简模式藏起，见 applyModeLayout）。
    QFrame *m_endpointDivider = nullptr;     // A/B 两个端点之间的横线
    QFrame *m_bridgeDivider = nullptr;       // 端点列与桥接块之间的竖线
    QWidget *m_endpointChips[2] = {};        // 状态栏的 A/B 连接片
    QWidget *m_bridgeStatusGroup = nullptr;  // 状态栏的「分隔线 + 桥接 + 状态」整组
    QWidget *m_cliChip = nullptr;            // 状态栏的 CLI 入口（本地控制服务不随它隐藏）
    TrafficPanel *m_traffic;
    SendPanel *m_sender;
    CommandPanel *m_commandPanel = nullptr;
    QLabel *m_routeStatus;

    // 通信运行时：GUI 组装与观察，命令与数据都经 Qt 队列跨线程。
    QThread *m_ioThread = nullptr;
    EndpointRuntime *m_runtime = nullptr;
    Transport::State m_endpointStates[2] = {Transport::State::Closed, Transport::State::Closed};
    EndpointAlertState *m_endpointAlerts[2] = {};
    bool m_alertsSuppressed[2] = {};
    QIcon m_normalWindowIcon;
    QIcon m_alertWindowIcons[2][2]; // warning/error × dim/bright
    int m_windowAlertLevel = 0;
    bool m_windowAlertBright = true;
    bool m_alertInputFilterInstalled = false;
    // 异常断开后置位，用户取消等待或重新打开后清掉。只在这一位为真时才按秒重试。
    bool m_recoverArmed[2] = {};
    // 用户取消了本次等待。在途的重试失败不能再把等待重新打开，直到用户再次点打开。
    bool m_recoverCancelled[2] = {};
    // 用户点停止后，随后到达的 Closed 不能再当成异常断开。
    bool m_userStop[2] = {};
    // 串口断线时的扫描代次。必须看到更新的一次扫描，才认为“设备重新出现”是新事实。
    quint64 m_serialRecoverAfterScan[2] = {};
    quint64 m_serialScanGeneration = 0;
    // 最近一次串口扫描快照。重试前用它确认同名设备已经重新出现。
    QSet<QString> m_presentSerialPorts;
    PortDiscoveryService *m_discovery = nullptr;
    QStringList m_endpointPeers[2];
    qint64 m_rxBytes = 0;
    qint64 m_txBytes = 0;
    qint64 m_droppedBytes = 0;
    // 只移动显示起点，保留会话累计值和速率采样基准。
    qint64 m_rxCounterStart = 0;
    qint64 m_txCounterStart = 0;
    qint64 m_rxBytesAtTick = 0;
    qint64 m_txBytesAtTick = 0;
    QTimer *m_rateTimer = nullptr;
    // 临时提示的复原计时器：单发，每次显示提示都重启，避免上一条的计时器提前清屏。
    QTimer *m_statusNoteTimer = nullptr;
    QLabel *m_rxStatus = nullptr;
    QLabel *m_txStatus = nullptr;
    QLabel *m_dropStatus = nullptr;
    QWidget *m_dropGroup = nullptr;
    QLabel *m_rxRate = nullptr;
    QLabel *m_txRate = nullptr;
    QLabel *m_trafficStatus = nullptr; // 监视区会话累计条数（面板经 summaryChanged 上报）
    QLabel *m_statusNote = nullptr;
    // A/B 连接状态各一块：圆点表示通断，文字是状态。临时提示不再借用这一格。
    QLabel *m_endpointState[2] = {nullptr, nullptr};
    QFrame *m_endpointDot[2] = {nullptr, nullptr};
    QToolButton *m_stayOnTop = nullptr;
    QToolButton *m_colorScheme = nullptr;
    ModeSwitch *m_expertToggle = nullptr;
    bool m_expertMode = true;
    // 扩展区是切到精简时被收起的（回专家时要展开）。用户自己点过「扩展」就清掉。只经 setExtensionCollapsedBySimple 改。
    bool m_extensionCollapsedBySimple = false;
    // followModeWithExtension 正在替用户收放扩展区：这一下不算用户自己点的。
    bool m_extensionFollowingMode = false;
    std::function<bool(const QStringList &)> m_leaveExpertConfirmation;
    QAction *m_schemeActions[3] = {};
    QPointer<SettingsDialog> m_settingsDialog;
    bool m_updatesAvailable = false;
    // 背景图：整窗与端口栏由本窗口画（paintEvent），数据区由监视面板画。
    Backdrop *m_backdrop = nullptr;
    QFrame *m_endpointBar = nullptr; // 「仅端口栏」时图只画进这块卡片
};
#endif // MAINWINDOW_H
