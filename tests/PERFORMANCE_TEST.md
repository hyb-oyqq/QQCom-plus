# QQCom-plus 性能验证

性能结论必须附工具链、载荷、速率、历史规模和测量口径。先通过功能回归，再单独运行探针；避免与构建/其他压测同时执行。硬件和长时间测试不能由一次微基准替代。

## 构建探针

在已加载 Qt/MSVC 环境的 cmd.exe、仓库根目录执行。GUI 探针使用仓库中的 `version/version.h`，构建约定见 [开发说明](../docs/DEVELOPMENT.md)。

```bat
mkdir build\framer-perf
cd build\framer-perf
qmake ..\..\tests\perf\receive_framer_perf.pro -spec win32-msvc "CONFIG+=release" "CONFIG-=debug"
nmake release
release\QQCom_framer_perf.exe
cd ..\..
```

其余 `.pro` 分别放在独立构建目录，以相同方式 qmake / nmake，Qt DLL 需在 PATH 或可执行文件旁：

| 工程 | 程序及示例参数 | 测量对象 |
| --- | --- | --- |
| `perf/receive_framer_perf.pro` | `QQCom_framer_perf.exe` | 分片结束符扫描及完整帧批处理，7 次中位数，验证输出长度/帧数 |
| `perf/traffic_perf.pro` | `QQCom_traffic_perf.exe 1024 20 200 1 0` | 实际主窗口/监视面板，载荷/批条数/批次数/拖动开关/投影行数/背景图（第 6 个参数，见下） |
| `perf/traffic_load_perf.pro` | `QQCom_traffic_load_perf.exe 1000000 10000 10 64 1 plain HEX` | 百万条历史、跨线程逐条投递、继续刷新与日志；参数为历史条数/每秒速率/秒数/载荷字节/日志开关/场景/格式/可选 RX 预览 TSV |
| `perf/command_table_perf.pro` | `QQCom_command_perf.exe 250 500` | 指令表删除条数/总行数 |
| `perf/command_refresh_perf.pro` | `QQCom_command_refresh_perf.exe 2000` | 指令表建行、布局、整表刷新及控件数量 |
| `perf/command_panel_perf.pro` | `QQCom_command_panel_perf.exe 500` | 4 组各 500 条指令，60 次勾选编辑、100 次数据快照、5 次无关组改名 |

`traffic_perf` 的第 6 个参数是背景图，缺省为 `0`：

| 值 | 背景 |
| --- | --- |
| `0` | 无（默认外观） |
| `1` | 整个窗口，半透明面板 |
| `2` | 整个窗口，毛玻璃面板 |
| `3` | 仅数据区 |

取 `1`–`3` 时在程序所在目录（`build/` 下）建临时目录，现生成一张 1920×1080 渐变加噪点的 PNG，经 `MainWindow::applyAppearance` 预览套用，遮罩、不透明度、模糊强度取默认值。不写偏好，也不复制进配置目录，退出时删除临时目录。取 `1`–`3` 时探针钉住亮色，取 `0` 时跟随系统明暗，所以有、无背景的对比要在亮色系统上跑，并在同一构建上交错运行。

组帧工程可传 `FRAMER_SOURCE_ROOT=<源码目录>`，目录需含 `app/receiveframer.*` 和 `domain/receiveframing.h`，用同一探针对照旧实现。指令探针另将结果写入当前工作目录的 `QQCom_cmdperf_out.txt` / `QQCom_cmdrefresh_out.txt`。

`command_panel_perf` 直接构建真实面板、管理器及持久化代码，以临时配置隔离日常数据。可传 `COMMAND_SOURCE_ROOT=<src目录>` 对照修改前源码，结果以微秒追加到当前工作目录的 `command_panel_perf.txt`。计时包含同步控件处理和配置序列化；勾选段不处理磁盘刷新或事件循环，改名段包含布局、事件处理和延迟析构。对照应在相同样式、平台、行数及 Kit 下交错运行至少 3 轮，并在构建结束后单独执行。

监视探针需同时看总周期、等待和长尾。所谓“净工作”是总周期减人为等待，等待期间也可能处理插入，不能单看该差值比较不同实现。历史重投影随条数增长；不要由小批次结果推断百万行仍不卡顿。批量文本编辑块应保留，逐字段单独插入会放大文档布局开销。

`traffic_load_perf` 使用独立临时配置、真实面板和 10 ms 心跳，默认合成带换行的载荷；`lag_*` 是心跳超出预期间隔的延迟，不是每条消息的端到端耗时。`max_backlog` 在心跳采样时比较已投递条数与已入模条数，包含排队信号和攒批，不能视作理论最大队列容量。预填历史直接进入真实模型，随后触发真实「应用过滤」；重建耗时包含尾部 40 ms 等待。场景 `changes` 在接收期间连续改变显示设置并两次应用过滤，检查旧任务取消、相同请求不重启且最终视图一致。场景 `transfer` 使用实际 FileTransferService / EndpointRuntime，把 32 MiB 文件经 TCP 发给独立线程，按字节数和 SHA-256 验收；日志开、关需交错重复比较。本地磁盘结果不能代表网络目录或慢盘。

验证 RAW 本地接受反馈链路时，可在该探针构建目录运行 `release\QQCom_traffic_load_perf.exe 0 0 1 64 0 transfer`，日志开启版本将倒数第二个参数改为 `1`。场景固定使用 16 KiB 块、零额外间隔，验收 `bytes=33554432`、`expected=33554432` 和 `sha256_ok=1`；它覆盖真实跨线程提交与对端接收，单次运行仅用于完整性验证，不作为优化前后的吞吐对比结论。

### 高频连续流与预览回放

在 `build/traffic-load-perf/` 中执行。`pure` 关闭前缀和颜色，`pure-nowrap` 还关闭自动换行，`hidden` 再关闭 RX 显示；这三种场景的合成载荷不带换行。`plain` 保持默认显示。比较时使用同一平台插件、窗口大小和数据源。

```bat
release\QQCom_traffic_load_perf.exe 0 2000 30 17 0 pure-nowrap HEX
release\QQCom_traffic_load_perf.exe 0 0 0 0 0 pure-nowrap HEX "QQCom-plus-preview.tsv"
```

传入单端点的预览 TSV（本程序「导出」生成，原 QQCom 导出的同格式文件也可以）时，历史条数必须为 0，速率、秒数和字节数由文件替代。只取未截断、时间非递减的 RX 记录，按相对毫秒时间和原始分块跨线程投递到面板，不打开串口、不发送数据。`replay_ok=1` 表示记录数及逐条原始字节核对通过；纯数据 HEX 回放还要检查 `display_ok=1`，对照每条 HEX 渲染结果拼接的完整文本。`lines` 是排版块数，不是协议帧数。此测试定位 GUI 开销，不能代替硬件接收、丢帧及转发验证。

### 大历史清空

在 `build/traffic-load-perf/` 下使用 Windows 平台插件，预填历史并等实际视图重建完成，再由同一生产者按顺序投递「清空」点击和新消息。速率为 0 模拟停收；非零时点击处理期间仍有新数据排队。`clear` 使用默认前缀和换行；`clear-pure` 关闭前缀、颜色和自动换行，`clear-pure-wrap` 保留自动换行，`clear-hidden` 还关闭 RX。传入 TSV 时历史条数设为 0，在回放至 3/4 时点击清空，按原顺序对账剩余记录。

```bat
release\QQCom_traffic_load_perf.exe 1000000 0 0 32 0 clear HEX
release\QQCom_traffic_load_perf.exe 1000000 2000 4 32 0 clear HEX
release\QQCom_traffic_load_perf.exe 1000000 2000 4 32 0 clear-pure HEX
release\QQCom_traffic_load_perf.exe 0 0 0 0 1 clear-pure HEX "QQCom-plus-preview.tsv"
```

`clear_ms` 是按钮同步调用耗时，不是内存释放耗时。`old_doc_reclaimed_ms` 是从点击到旧文档销毁的时间（原地清空为 0），`lag_max_ms` 包含后续回收期间的心跳超时。必须同时检查 `cleared=1`、`post_clear_order_ok=1`、回收后的内存与延迟，不能只测按钮返回。

### 大历史切换编码

`switch` 使用前缀和自动换行，`switch-pure` 关闭前缀、颜色及自动换行。历史使用带换行的合成载荷。传入目标格式，切到 HEX 时从 UTF-8 开始，其他目标从 HEX 开始。此场景只测静态历史，速率、秒数、记录设为 0，不传 TSV。

```bat
release\QQCom_traffic_load_perf.exe 250000 0 0 32 0 switch HEX
release\QQCom_traffic_load_perf.exe 250000 0 0 32 0 switch-pure HEX
release\QQCom_traffic_load_perf.exe 250000 0 0 32 0 switch UTF-8
```

`first_tail_ms` 从切换组合框开始，包含防抖时间，测到当前显示文本能读出目标编码的最后一条载荷为止，不是显示器实际出帧时间。`switch_total_ms` 还需等待全量重建结束。`switch_ok=1` 要求完整视图末条内容、计数与模型相符；另看心跳 `lag_max_ms`，不把局部预览等同于完成。

## 真实链路与事件延迟

用 `QQCOM_TEST_PREFERENCES` 指向独立的测试 INI 文件，不要用含定时发送、自动记录等设置的日常工作配置做吞吐比较。全新的 INI 会按普通模式启动，要测完整界面时先把状态栏的模式开关拨到「专家」，或事先在 INI 里写上 `[window]` 下的 `expertMode=true`。背景图也跟着存到这份 INI 旁边的 `backgrounds/`，不动日常配置里的图。探针只在显式传参时启用，每轮使用新的输出文件：

```powershell
$env:QQCOM_TEST_PREFERENCES = Join-Path $PWD 'build/stress-prefs.ini'
.\build\release\release\QQCom-plus.exe --auto-open tcp-server:9000 --latency-probe build/probe.txt
python tests/stress/traffic_stress.py --proto tcp --host 127.0.0.1 --port 9000 --rate 500 --size 256 --duration 30
python tests/stress/analyze_probe.py build/probe.txt
python tests/stress/soak_trend.py build/probe.txt --bucket 30
```

`--auto-open` 支持 `tcp-server:<port>`、`udp:<port>`、`tcp-client:<host>:<port>`、`serial:<name>`，只作用于端点 A。UDP 发压改用 `--proto udp`；`--ramp` 将发送速率从 0 线性升至指定值。纯标准库脚本无需 Python 第三方依赖。

自动换行的低速与高频观察也使用同一发压工具，例如 `--rate 20 --size 1024 --duration 10` 和 `--rate 50 --size 1024 --duration 5`，在界面开启换行后观察。报文载荷由序号确定，便于复现和对账。

报文含 8 字节递增序号、8 字节毫秒时间戳和填充，脚本输出 `sent_packets / sent_bytes / actual_rate / errors`。TCP 为字节流，readyRead/组帧记录数不等于发送次数，按 RX 字节对账；UDP 还需检查来源和报文序号。仅看发送端“无错误”不能证明接收端无丢失。

GUI 探针使用 20 ms QTimer，每 25 次采样输出：

```text
epoch_ms sample_count P50_ms P95_ms P99_ms MAX_ms record_count rx_bytes
```

25 个样本的最近秩 P99 等于 MAX；相邻两行也是最大值型判据，实际覆盖时长在繁忙时会超过一秒。分析脚本的 `sec_window_P99_max` 是历史名称，不是严格的全程 P99。趋势脚本给出各桶最大值，不应将其解读为全桶原始样本的百分位。

建议载荷 64/256/1024 B，速率 100/500/1000/2000/5000/10000 条每秒逐档测试，每档至少 30 秒。以窗口最大延迟超过 50 ms 作为交互卡顿观察线，同时记录字节对账、内存、历史条数和是否开启写盘/换行。记录开关、编码、过滤和组帧配置必须一致。

长稳测试至少一小时，观察固定速率下内存和延迟趋势，并检查切格式、应用过滤、滚动、正常关闭排空。当前入口队列无容量，模型/视图虽有安全阀仍不保证长期总内存有界；历史重建已分批，旧文档回收的单批操作和慢盘同步日志仍可能出现停顿。测试结束正常关闭窗口，不用强杀来验证退出完整性。

所有原始结果和截图写入 `build/`，不提交临时日志。回归测试及人工硬件验收见 [开发说明](../docs/DEVELOPMENT.md)。
