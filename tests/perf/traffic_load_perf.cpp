// 百万行历史、无换行连续流或 RX 预览回放；独立临时偏好与日志，不读取用户配置。
// 参数：历史条数、每秒速率、持续秒数、载荷字节数、记录开关、场景、格式、可选 RX 预览 TSV。
#include "ui/common/apptheme.h"
#include "ui/panels/traffic/trafficpanel.h"
#include "persistence/preferencesstore.h"
#include "app/endpointruntime.h"
#include "app/filetransferservice.h"
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QDir>
#include <QFile>
#include <QPointer>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTimer>
#include <QThread>
#include <QTcpServer>
#include <QTcpSocket>
#include <QtTest>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <future>
#include <thread>
#include <utility>
#include <windows.h>
#include <psapi.h>

static double memoryMiB()
{
    PROCESS_MEMORY_COUNTERS counters{};
    GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters));
    return counters.WorkingSetSize / 1048576.0;
}

// 单端点 RX 回放。计时前读完预览，只向面板投递，不打开设备或执行发送。
static bool loadPreview(const QString &path, QList<Traffic::Message> &rows, const PortDraft &port)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    // 本程序导出的预览，以及原 QQCom 导出的同格式预览。
    const QByteArray title = file.readLine().trimmed();
    if ((title != "# QQCom-plus traffic preview" && title != "# QQCom traffic preview")
        || !file.readLine().startsWith("Time\tPort\tPeer\tDirection\t")) return false;
    while (!file.atEnd()) {
        const auto fields = file.readLine().split('\t');
        if (fields.size() != 10) return false;
        if (fields.at(3) != "RX") continue;
        Traffic::Message m;
        m.timestamp = QDateTime::fromString(QString::fromLatin1(fields.at(0)), Qt::ISODateWithMs);
        m.source = Traffic::makeSource(port, 0);
        m.id = rows.size() + 1;
        const auto hex = fields.at(9).trimmed();
        m.raw = QByteArray::fromHex(hex);
        m.rawLength = m.raw.size();
        bool validLength = false;
        const auto bytes = fields.at(7).toLongLong(&validLength);
        if (!m.timestamp.isValid() || (!rows.isEmpty() && m.timestamp < rows.constLast().timestamp)
            || fields.at(8) != "no" || !validLength || bytes != m.rawLength
            || m.raw.toHex(' ').toUpper() != hex) return false;
        rows.append(std::move(m));
    }
    return !rows.isEmpty();
}

// 真正的 RAW 文件发送服务 → I/O 线程 TCP → 独立线程接收并 SHA-256 对账。
static int transferProbe(TrafficPanel &panel, const QString &directory, bool logging)
{
    const QString path = directory + "/payload.txt";
    QFile source(path);
    if (!source.open(QIODevice::WriteOnly)) return 2;
    QByteArray unit(127, 'a');
    unit += '\n';
    QByteArray payload;
    for (int i = 0; i < 8192; ++i) payload += unit;
    QCryptographicHash sourceHash(QCryptographicHash::Sha256);
    for (int i = 0; i < 32; ++i) { source.write(payload); sourceHash.addData(payload); }
    source.close();
    constexpr qint64 FileBytes = 32LL * 1024 * 1024;
    std::promise<quint16> listening;
    std::atomic<qint64> received{0};
    std::atomic<bool> peerDone{false};
    QByteArray receivedHash;
    std::thread peer([&] {
        QTcpServer server;
        if (!server.listen(QHostAddress::LocalHost, 0)) { listening.set_value(0); peerDone = true; return; }
        listening.set_value(server.serverPort());
        if (server.waitForNewConnection(15000)) {
            auto *socket = server.nextPendingConnection();
            QCryptographicHash hash(QCryptographicHash::Sha256);
            while (received < FileBytes && socket->state() == QAbstractSocket::ConnectedState) {
                if (socket->bytesAvailable() == 0 && !socket->waitForReadyRead(15000)) break;
                const auto data = socket->readAll();
                received += data.size();
                hash.addData(data);
            }
            receivedHash = hash.result();
        }
        peerDone = true;
    });
    const quint16 portNumber = listening.get_future().get();
    auto *runtime = new EndpointRuntime;
    QThread io;
    runtime->moveToThread(&io);
    QObject::connect(&io, &QThread::finished, runtime, &QObject::deleteLater);
    QObject::connect(runtime, &EndpointRuntime::messageReceived, &panel, &TrafficPanel::appendMessage);
    bool open = false;
    QObject::connect(runtime, &EndpointRuntime::endpointStateChanged, &panel,
        [&](int, int state, const QString &) { open = state == int(Transport::State::Open); });
    io.start();
    PortDraft port;
    port.kind = PortDraft::TcpClient;
    port.values["client.host"] = "127.0.0.1";
    port.values["client.port"] = portNumber;
    panel.setPorts({port});
    QMetaObject::invokeMethod(runtime, [=] { runtime->openEndpoint(0, port); }, Qt::QueuedConnection);
    QElapsedTimer timer;
    timer.start();
    while (!open && timer.elapsed() < 10000) QTest::qWait(1);
    FileTransferService transfer;
    transfer.setRuntime(runtime);
    bool failed = !open;
    QObject::connect(&transfer, &FileTransferService::transferFailed, &panel,
        [&](const QString &reason) { std::fprintf(stderr, "%s\n", qPrintable(reason)); failed = true; });
    auto *record = panel.findChild<QAction *>("recordTraffic");
    record->setChecked(logging);
    QVector<double> lags;
    QElapsedTimer tick;
    tick.start();
    QTimer heartbeat;
    heartbeat.setInterval(10);
    QObject::connect(&heartbeat, &QTimer::timeout, &panel, [&] {
        lags.append(qMax(0.0, tick.nsecsElapsed() / 1e6 - 10)); tick.restart();
    });
    heartbeat.start();
    timer.restart();
    if (open) transfer.startRawSend(0, path, {}, 16 * 1024, 0);
    while (timer.elapsed() < 120000 && (!peerDone || transfer.isBusy()))
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    const qint64 elapsed = timer.elapsed();
    transfer.stop();
    QMetaObject::invokeMethod(runtime, &EndpointRuntime::shutdown, Qt::BlockingQueuedConnection);
    io.quit(); io.wait();
    peer.join();
    QTest::qWait(100);
    record->setChecked(false);
    heartbeat.stop();
    std::sort(lags.begin(), lags.end());
    const bool hashOk = receivedHash == sourceHash.result();
    std::printf("transfer_log=%d bytes=%lld expected=%lld sha256_ok=%d total_ms=%lld MiB_s=%.2f lag_p95_ms=%.2f lag_max_ms=%.2f\n",
        logging, received.load(), FileBytes, hashOk, elapsed, elapsed ? 32000.0 / elapsed : 0.0,
        lags.isEmpty() ? 0 : lags.at(lags.size() * 95 / 100), lags.isEmpty() ? 0 : lags.last());
    return !failed && received == FileBytes && hashOk ? 0 : 1;
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    QApplication::setStyle("Fusion");
    app.setStyleSheet(AppTheme::defaultStyleSheet(false));
    const int history = argc > 1 ? std::atoi(argv[1]) : 1000000;
    const int rate = argc > 2 ? std::atoi(argv[2]) : 10000;
    const int seconds = argc > 3 ? std::atoi(argv[3]) : 10;
    const int bytes = argc > 4 ? std::atoi(argv[4]) : 64;
    const bool logging = argc > 5 && std::atoi(argv[5]);
    const QByteArray scenario = argc > 6 ? argv[6] : "plain";
    const bool switching = scenario == "switch" || scenario == "switch-pure";
    const bool clearPure = scenario == "clear-pure" || scenario == "clear-pure-wrap";
    const bool clearing = scenario == "clear" || clearPure || scenario == "clear-hidden";
    const bool hidden = scenario == "hidden" || scenario == "clear-hidden";
    const bool pure = hidden || clearPure || scenario == "switch-pure"
        || scenario == "pure" || scenario == "pure-nowrap";
    PortDraft port;
    QList<Traffic::Message> replay;
    if (argc > 8 && (history != 0 || !loadPreview(app.arguments().at(8), replay, port))) {
        std::fprintf(stderr, "Expected history=0 and an untruncated, time-ordered QQCom RX preview.\n");
        return 2;
    }
    if (switching && (!replay.isEmpty() || history < 1 || logging || rate != 0 || seconds != 0)) {
        std::fprintf(stderr, "Switch expects positive history, rate=seconds=log=0 and no TSV.\n");
        return 2;
    }
    QTemporaryDir dir;
    PreferencesStore prefs(nullptr, dir.filePath("perf.ini"));
    const auto target = argc > 7 ? QString::fromLocal8Bit(argv[7]) : QStringLiteral("UTF-8");
    prefs.setValue("traffic/format", switching ? (target == "HEX" ? "UTF-8" : "HEX") : target);
    prefs.setValue("traffic/recordPath", dir.filePath("load.log"));
    if (pure) {
        prefs.setValue("traffic/prefix", false);
        prefs.setValue("traffic/showAnsi", false);
        prefs.setValue("traffic/autoWrap", scenario == "pure" || scenario == "clear-pure-wrap");
        prefs.setValue("filter/rx", !hidden);
    }
    TrafficPanel panel;
    panel.setPreferences(&prefs);
    panel.setPorts({port});
    panel.resize(1400, 900);
    panel.show();
    QTest::qWait(100);
    if (scenario == "transfer") return transferProbe(panel, dir.path(), logging);
    auto *model = panel.findChild<TrafficModel *>();
    auto *text = panel.findChild<TrafficTextView *>();
    auto *apply = panel.findChild<QPushButton *>("filterRebuild");
    auto *record = panel.findChild<QAction *>("recordTraffic");
    const auto message = [port, bytes, pure, switching](quint64 id) {
        Traffic::Message m;
        m.id = id;
        m.timestamp = QDateTime::currentDateTime();
        m.direction = Traffic::Direction::Receive;
        m.source.endpointId = port.id;
        m.source.endpointIndex = 0;
        m.source.endpointKind = PortDraft::TcpClient;
        m.raw = QByteArray(qMax(16, bytes), 'x');
        const auto tag = QByteArray::number(id);
        std::copy(tag.cbegin(), tag.cend(), m.raw.begin());
        if (!pure || switching) m.raw.back() = '\n';
        m.rawLength = m.raw.size();
        return m;
    };
    std::printf("Qt=%s history=%d rate=%d seconds=%d bytes=%d log=%d scenario=%s format=%s replay_rows=%lld\n",
        qVersion(), history, rate, seconds, bytes, logging, scenario.constData(),
        qPrintable(panel.automationState().value("format").toString()), qint64(replay.size()));
    std::fflush(stdout);
    for (int start = 0; start < history; start += 5000) {
        QList<Traffic::Message> batch;
        for (int n = start; n < qMin(history, start + 5000); ++n) batch.append(message(n + 1));
        model->appendRecords(std::move(batch));
    }
    QVector<double> lags;
    std::atomic<int> posted{0};
    int maxBacklog = 0;
    int queueOffset = history;
    QElapsedTimer tick;
    tick.start();
    QTimer heartbeat;
    heartbeat.setTimerType(Qt::PreciseTimer);
    heartbeat.setInterval(10);
    QObject::connect(&heartbeat, &QTimer::timeout, &panel, [&] {
        const double lag = qMax(0.0, tick.nsecsElapsed() / 1e6 - 10);
        lags.append(lag);
        maxBacklog = qMax(maxBacklog, posted.load() + queueOffset - model->rowCount());
        if (lag > 100) std::printf("lag_ms=%.2f model_rows=%d text_lines=%d projecting=%d\n",
            lag, model->rowCount(), text->lineCount(), panel.isReprojecting());
        tick.restart();
    });
    heartbeat.start();
    QElapsedTimer projection;
    projection.start();
    apply->setEnabled(true); // 直接预填模型后，模拟正常接收已启用的「应用过滤」。
    apply->click();
    const double callMs = projection.nsecsElapsed() / 1e6;
    while (projection.elapsed() < 120000
           && (panel.isReprojecting() || (!pure && text->lineCount() < qMax(1, history))))
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    QTest::qWait(40);
    if (panel.isReprojecting() || panel.totalAccepted() != quint64(hidden ? 0 : history)) {
        std::fprintf(stderr, "Initial projection incomplete.\n");
        return 1;
    }
    std::printf("projection_call_ms=%.2f projection_total_ms=%lld lines=%d memory_MiB=%.0f lag_max_ms=%.2f\n",
        callMs, projection.elapsed(), text->lineCount(), memoryMiB(),
        lags.isEmpty() ? 0 : *std::max_element(lags.cbegin(), lags.cend()));
    lags.clear(); tick.restart();
    std::fflush(stdout);
    if (switching) {
        auto *combo = panel.findChild<QComboBox *>("trafficFormat");
        const int index = combo->findText(target);
        if (index < 0 || model->rowCount() != history || panel.isReprojecting()) return 2;
        const auto format = PayloadCodec::formats().at(index);
        const auto tail = PayloadCodec::renderMultiline(model->record(history - 1).raw, format);
        if (tail.size() > 65536) return 2; // CLI 尾部读取上限
        QElapsedTimer change;
        change.start();
        combo->setCurrentIndex(index);
        const double switchCallMs = change.nsecsElapsed() / 1e6;
        qint64 firstTailMs = -1;
        do {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            if (firstTailMs < 0 && panel.readDisplayedText(int(tail.size())).value("text").toString().endsWith(tail))
                firstTailMs = change.elapsed();
        } while (change.elapsed() < 120000 && (firstTailMs < 0 || panel.isReprojecting()));
        const auto totalMs = change.elapsed();
        QTest::qWait(40);
        const bool ok = !panel.isReprojecting() && firstTailMs >= 0 && text->displayedTail(65536).endsWith(tail)
            && panel.totalAccepted() == quint64(history) && model->rowCount() == history;
        std::printf("target=%s switch_call_ms=%.2f first_tail_ms=%lld switch_total_ms=%lld lag_max_ms=%.2f lines=%d memory_MiB=%.0f switch_ok=%d\n",
            qPrintable(target), switchCallMs, firstTailMs, totalMs,
            lags.isEmpty() ? 0 : *std::max_element(lags.cbegin(), lags.cend()), text->lineCount(), memoryMiB(), ok);
        return ok ? 0 : 1;
    }
    record->setChecked(logging);
    std::atomic<bool> done{false};
    const int total = replay.isEmpty() ? rate * seconds : int(replay.size());
    QElapsedTimer stream;
    stream.start();
    // 预填场景一开始就清空；真实预览在 3/4 处清空，覆盖已有滚动、攒批和日志的情况。
    const int clearAfter = clearing ? int(replay.size() * 3 / 4) : 0;
    bool cleared = false;
    QElapsedTimer clearClock;
    QPointer<QTextDocument> retired;
    qint64 reclaimedMs = 0;
    if (scenario == "changes") {
        QTimer::singleShot(2000, &panel, [&] {
            auto *stamp = panel.findChild<QAction *>("prefixTimestamp");
            stamp->setChecked(false);
            apply->click();
            stamp->setChecked(true);
            apply->click();
        });
    }
    QString logBefore, logAfter;
    const auto clickClear = [&] {
        const auto oldId = model->historyId();
        const int oldRows = model->rowCount();
        const auto before = panel.automationState();
        logBefore = before.value("logFile").toString();
        const int pending = before.value("pendingRows").toInt();
        const int oldBlocks = text->lineCount();
        retired = text->document();
        auto *button = panel.findChild<QPushButton *>("clearTraffic");
        clearClock.start();
        button->click();
        const double clearMs = clearClock.nsecsElapsed() / 1e6;
        logAfter = panel.automationState().value("logFile").toString();
        if (retired == text->document()) retired.clear();
        if (retired) reclaimedMs = -1;
        queueOffset = -clearAfter;
        cleared = oldRows + pending == history + clearAfter && model->rowCount() == 0
            && model->historyId() != oldId && !panel.isReprojecting() && panel.totalAccepted() == 0
            && text->document()->isEmpty() && panel.automationState().value("pendingRows").toInt() == 0;
        std::printf("clear_ms=%.2f old_rows=%d pending=%d old_blocks=%d cleared=%d memory_MiB=%.0f\n",
            clearMs, oldRows, pending, oldBlocks, cleared, memoryMiB());
        std::fflush(stdout);
    };
    std::thread producer([&] {
        // 同一个生产者有序投递点击和新记录；点击处理期间数据仍按原速到达。
        if (clearing && clearAfter == 0) QMetaObject::invokeMethod(&panel, clickClear, Qt::QueuedConnection);
        const auto start = std::chrono::steady_clock::now();
        for (int n = 0; n < total; ++n) {
            if (!replay.isEmpty()) {
                const auto offset = replay.constFirst().timestamp.msecsTo(replay.at(n).timestamp);
                std::this_thread::sleep_until(start + std::chrono::milliseconds(offset));
            } else if (n % qMax(1, rate / 200) == 0)
                std::this_thread::sleep_until(start + std::chrono::microseconds(qint64(n) * 1000000 / rate));
            auto m = replay.isEmpty() ? message(quint64(history) + n + 1) : replay.at(n);
            QMetaObject::invokeMethod(&panel, [&panel, m = std::move(m)] { panel.appendMessage(m); }, Qt::QueuedConnection);
            posted = n + 1;
            if (n + 1 == clearAfter) QMetaObject::invokeMethod(&panel, clickClear, Qt::QueuedConnection);
        }
        done = true;
    });
    const int expected = clearing ? total - clearAfter : history + total;
    const auto durationMs = replay.isEmpty() ? qint64(seconds) * 1000
        : replay.constFirst().timestamp.msecsTo(replay.constLast().timestamp);
    while (stream.elapsed() < qMax(120000LL, durationMs + 30000)
           && (!done || model->rowCount() < expected || panel.isReprojecting()
               || (clearing && (retired || stream.elapsed() < qMax(2000LL, durationMs))))) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        if (reclaimedMs < 0 && !retired) reclaimedMs = clearClock.elapsed();
        QThread::msleep(1);
    }
    producer.join();
    const qint64 elapsed = stream.elapsed();
    record->setChecked(false);
    QTest::qWait(50);
    heartbeat.stop();
    std::sort(lags.begin(), lags.end());
    const double p95 = lags.isEmpty() ? 0 : lags.at(qMin(lags.size() - 1, lags.size() * 95 / 100));
    const double max = lags.isEmpty() ? 0 : lags.last();
    qint64 logBytes = 0;
    for (const auto &info : QDir(dir.path()).entryInfoList({"load-*.log"}, QDir::Files)) logBytes += info.size();
    std::printf("stream_ms=%lld rows=%d expected=%d lines=%d lag_p95_ms=%.2f lag_max_ms=%.2f max_backlog=%d memory_MiB=%.0f log_bytes=%lld\n",
        elapsed, model->rowCount(), expected, text->lineCount(), p95, max, maxBacklog, memoryMiB(), logBytes);
    bool intact = model->rowCount() == expected && panel.totalAccepted() == quint64(hidden ? 0 : expected);
    if (clearing) {
        intact = intact && cleared && !retired;
        for (int i = 0; intact && i < expected; ++i)
            intact = model->record(i).id == quint64(history) + clearAfter + i + 1;
        std::printf("post_clear_order_ok=%d old_doc_reclaimed_ms=%lld\n", intact, reclaimedMs);
    }
    if (hidden) intact = intact && text->document()->isEmpty();
    if (clearing && logging && !replay.isEmpty() && target == "HEX") {
        // 回放按原始分块逐条比对，两个日志的边界必须与按钮所在的队列位置一致。
        int matched = 0;
        if (logBefore == logAfter) return 1;
        for (const auto &path : {logBefore, logAfter}) {
            QFile log(path);
            if (!log.open(QIODevice::ReadOnly | QIODevice::Text)) return 1;
            while (!log.atEnd()) {
                const auto line = log.readLine();
                if (line.startsWith('#')) continue;
                if (matched >= total || line.split('\t').value(4).trimmed() != replay.at(matched).raw.toHex(' ').toUpper())
                    return 1;
                ++matched;
            }
            if (matched != (path == logBefore ? clearAfter : total)) return 1;
        }
        intact = intact && matched == total;
        std::printf("log_rows=%d expected_log_rows=%d\n", matched, total);
    }
    if (!replay.isEmpty()) {
        for (int i = 0; intact && i < expected; ++i)
            intact = model->record(i).raw == replay.at(clearAfter + i).raw;
        std::printf("rx_bytes=%lld replay_ok=%d\n", model->rawBytes(), intact);
        if (pure && !hidden && panel.automationState().value("format").toString() == "HEX") {
            // 在计时窗口外验证包括所有排版边界的整段文本，不以已入模代替已显示。
            QString rendered;
            for (int i = clearAfter; i < total; ++i)
                rendered += PayloadCodec::render(replay.at(i).raw, PayloadCodec::Format::Hex);
            const bool matches = text->displayedLength() == rendered.size()
                && text->displayedTail(text->displayedLength()) == rendered;
            std::printf("hex_chars=%lld display_ok=%d\n", qint64(rendered.size()), matches);
            intact = intact && matches;
        }
    }
    return intact && (pure || text->lineCount() >= qMax(1, expected)) ? 0 : 1;
}
