#include "updateservice.h"

#include "packagedownload.h"

#include <QApplication>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMessageBox>
#include <QMutex>
#include <QMutexLocker>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkProxyFactory>
#include <QNetworkProxyQuery>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QProgressBar>
#include <QProgressDialog>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QStringList>
#include <QTimer>

#include <algorithm>
#include <functional>
#include <iterator>
#include <utility>

namespace {

// 清单检查必须很快结束。下载连续 10 秒没有新字节就视为断流，中断这一次再试：已收到的部分留在 .part 里，
// 下一次带 Range 接着下，服务器不支持续传时从头下。次数用尽才向用户报失败。
// 两次尝试之间的间隔一次比一次长：网络瞬间就失败时（Wi-Fi 断开、代理切换节点），4 次机会不会在一秒内用光，
// 短暂的中断能等过去，.part 也就能接着续传。
constexpr int ManifestTimeoutMs = 10 * 1000;
constexpr int AutoDirectManifestTimeoutMs = 5 * 1000;
constexpr int DownloadStallMs = 10 * 1000;
constexpr int DownloadMaxAttempts = 4;
// 第 2、3、4 次尝试之前各等多久。
constexpr int DownloadRetryPausesMs[] = {400, 3000, 8000};
constexpr int DownloadProbeTimeoutMs = 3 * 1000;
constexpr int StatusNoteMs = 8 * 1000;

QNetworkRequest httpsRequest(const QUrl &url, const QString &userAgent, int timeoutMs)
{
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, userAgent);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    // VPN 隧道上 Qt 默认的 HTTP/2 容易把流控停住，进度随机卡住。经 manager 的清单与测速请求都走 HTTP/1.1。
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    request.setTransferTimeout(timeoutMs);
    return request;
}

// 和更新器共用这一份日志。下载卡住时进度框没有原因，打开这个文件就能看到停在哪。
QString updateLogPath()
{
    const QString overridePath = qEnvironmentVariable("QQCOM_UPDATE_LOG");
    if (!overridePath.isEmpty()) return overridePath;
    return QStandardPaths::writableLocation(QStandardPaths::TempLocation)
           + QStringLiteral("/QQCom-plus-update/update.log");
}

QMutex &updateLogMutex()
{
    static QMutex mutex;
    return mutex;
}

// 界面只报状态。时间、字节数、HTTP 码和 Qt 错误串写入 update.log，不给用户看。
void logUpdateProblem(const QString &detail)
{
    if (detail.isEmpty()) return;
    qWarning().noquote() << "QQCom-plus update:" << detail;
    const QString path = updateLogPath();
    QDir().mkpath(QFileInfo(path).absolutePath());
    // 带 UTC 偏移的 ISO 8601，毫秒精度，零偏移写 Z。更新器脚本写 7 位小数和 ±hh:mm，两边写法不同，
    // 按时刻而不是按字符串比较。
    const QDateTime now = QDateTime::currentDateTime();
    const QString line = now.toOffsetFromUtc(now.offsetFromUtc()).toString(Qt::ISODateWithMs)
                         + QLatin1Char(' ') + detail + QLatin1Char('\n');
    const QMutexLocker locker(&updateLogMutex());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) return;
    file.write(line.toUtf8());
}

// 校验日志里的实际 SHA-256；文件读不了时返回空串，调用方在日志里写 unreadable。
QString fileSha256Hex(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file)) return {};
    return QString::fromLatin1(hash.result().toHex());
}

// 重定向地址上的 token 不写进日志。
QString safeUrl(const QUrl &url)
{
    QUrl copy = url;
    copy.setUserInfo({});
    copy.setQuery({});
    copy.setFragment({});
    return copy.toString();
}

QString proxySummary(const QList<QNetworkProxy> &proxies)
{
    if (proxies.isEmpty()) return QStringLiteral("none");
    QStringList parts;
    for (const QNetworkProxy &proxy : proxies) {
        const QString endpoint = proxy.hostName().isEmpty()
                                     ? QString()
                                     : QStringLiteral(" %1:%2").arg(proxy.hostName()).arg(proxy.port());
        switch (proxy.type()) {
        case QNetworkProxy::NoProxy: parts << QStringLiteral("direct"); break;
        case QNetworkProxy::DefaultProxy: parts << QStringLiteral("default"); break;
        case QNetworkProxy::Socks5Proxy: parts << QStringLiteral("socks5") + endpoint; break;
        case QNetworkProxy::HttpProxy: parts << QStringLiteral("http") + endpoint; break;
        case QNetworkProxy::HttpCachingProxy: parts << QStringLiteral("http-cache") + endpoint; break;
        case QNetworkProxy::FtpCachingProxy: parts << QStringLiteral("ftp-cache") + endpoint; break;
        }
    }
    return parts.join(QStringLiteral(", "));
}

void logReplyProblem(QNetworkReply *reply, bool stalled)
{
    const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    QStringList parts;
    if (stalled) parts << QStringLiteral("stalled");
    parts << QStringLiteral("qt %1").arg(int(reply->error()));
    if (http > 0) parts << QStringLiteral("HTTP %1").arg(http);
    if (reply->error() != QNetworkReply::NoError && !reply->errorString().isEmpty())
        parts << reply->errorString();
    else if (reply->error() == QNetworkReply::NoError && !isAllowedUpdateUrl(reply->url()))
        parts << QStringLiteral("final URL is not an allowed update URL");
    logUpdateProblem(parts.join(QLatin1Char(' ')));
}

// 安装包一次尝试失败的那一行：[stalled ]package [HTTP <码> ]<错误>。收到了最终应答才带状态码，
// 跳转途中的 3xx 不算。
void logPackageProblem(int httpStatus, const QString &problem, bool stalled)
{
    QString line = stalled ? QStringLiteral("stalled package") : QStringLiteral("package");
    if (httpStatus > 0) line += QStringLiteral(" HTTP %1").arg(httpStatus);
    logUpdateProblem(line + QLatin1Char(' ') + problem);
}

// 查一次系统代理，记一行 "proxy <地址> -> <结果>"。lookup 为空时查 Windows 的系统代理设置。
QList<QNetworkProxy> lookupSystemProxy(const QNetworkProxyQuery &query,
                                       const std::function<QList<QNetworkProxy>(const QNetworkProxyQuery &)> &lookup = {})
{
    const QList<QNetworkProxy> proxies = lookup ? lookup(query) : QNetworkProxyFactory::systemProxyForQuery(query);
    logUpdateProblem(QStringLiteral("proxy %1 -> %2").arg(safeUrl(query.url()), proxySummary(proxies)));
    return proxies;
}

// 只给更新的 manager 用（安装包连接见 socketProxyFor）。Qt 默认不读系统代理，VPN 开着时代理会拦住直连。
class SystemProxyFactory final : public QNetworkProxyFactory
{
public:
    QList<QNetworkProxy> queryProxy(const QNetworkProxyQuery &query) override
    {
        const QList<QNetworkProxy> proxies = lookupSystemProxy(query);
        if (proxies.isEmpty()) return {QNetworkProxy(QNetworkProxy::NoProxy)};
        return proxies;
    }
};

// 只留下影响网络访问的部分：不是自定义代理时，类型、地址、端口不起作用。
UpdateProxy effectiveProxy(const UpdateProxy &proxy)
{
    UpdateProxy effective;
    effective.mode = proxy.mode;
    if (proxy.mode == UpdateProxy::Mode::Custom) {
        effective.type = proxy.type;
        effective.host = proxy.host.trimmed();
        effective.port = proxy.port;
    }
    return effective;
}

// 不调用 exec()：事件循环继续跑，超时定时器才能把卡住的传输掐掉。
void showNotice(QMessageBox::Icon icon, const QString &message)
{
    auto *box = new QMessageBox(icon, QObject::tr("QQCom-plus 更新"), message, QMessageBox::Ok);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setWindowModality(Qt::NonModal);
    box->show();
    box->raise();
}

} // namespace

bool configureUpdateProxy(QNetworkAccessManager *manager, UpdateProxy *current, const UpdateProxy &wanted)
{
    const UpdateProxy proxy = effectiveProxy(wanted);
    const bool socks5 = proxy.type == UpdateProxy::Type::Socks5;
    switch (proxy.mode) {
    case UpdateProxy::Mode::System:
        break;
    case UpdateProxy::Mode::None:
        logUpdateProblem(QStringLiteral("proxy mode none"));
        break;
    case UpdateProxy::Mode::Custom:
        if (!proxy.isComplete()) {
            logUpdateProblem(QStringLiteral("proxy mode custom without host or port, request not sent"));
            return false;
        }
        logUpdateProblem(QStringLiteral("proxy mode custom %1 %2:%3")
                             .arg(socks5 ? QStringLiteral("socks5") : QStringLiteral("http"), proxy.host)
                             .arg(proxy.port));
        break;
    }
    if (proxy == *current) return true;
    switch (proxy.mode) {
    case UpdateProxy::Mode::System:
        manager->setProxyFactory(new SystemProxyFactory);
        break;
    case UpdateProxy::Mode::None:
        manager->setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
        break;
    case UpdateProxy::Mode::Custom:
        manager->setProxy(QNetworkProxy(socks5 ? QNetworkProxy::Socks5Proxy : QNetworkProxy::HttpProxy, proxy.host,
                                        quint16(proxy.port)));
        break;
    }
    *current = proxy;
    return true;
}

QNetworkProxy socketProxyFor(const UpdateProxy &proxy, const QUrl &url,
                             const std::function<QList<QNetworkProxy>(const QNetworkProxyQuery &)> &systemLookup)
{
    const UpdateProxy effective = effectiveProxy(proxy);
    switch (effective.mode) {
    case UpdateProxy::Mode::None:
        return QNetworkProxy(QNetworkProxy::NoProxy);
    case UpdateProxy::Mode::Custom:
        return QNetworkProxy(effective.type == UpdateProxy::Type::Socks5 ? QNetworkProxy::Socks5Proxy
                                                                         : QNetworkProxy::HttpProxy,
                             effective.host, quint16(effective.port));
    case UpdateProxy::Mode::System:
        break;
    }
    const QList<QNetworkProxy> proxies = lookupSystemProxy(QNetworkProxyQuery(url), systemLookup);
    if (proxies.isEmpty()) return QNetworkProxy(QNetworkProxy::NoProxy);
    const QNetworkProxy &first = proxies.first();
    switch (first.type()) {
    case QNetworkProxy::HttpCachingProxy:
        // 套接字只能用带隧道能力的代理。新建一个 HttpProxy，能力按 HttpProxy 的默认值，不沿用缓存代理的。
        return QNetworkProxy(QNetworkProxy::HttpProxy, first.hostName(), first.port(), first.user(),
                             first.password());
    case QNetworkProxy::DefaultProxy:
    case QNetworkProxy::NoProxy:
        return QNetworkProxy(QNetworkProxy::NoProxy);
    default:
        return first;
    }
}

UpdateService::UpdateService(QString currentVersion, QObject *parent)
    : QObject(parent)
    , m_network(new QNetworkAccessManager(this))
    , m_probeNetwork(new QNetworkAccessManager(this))
    , m_directProbeUrl(QString::fromLatin1(RawManifestUrl))
    , m_downloadStallMs(DownloadStallMs)
    , m_retryPausesMs(std::begin(DownloadRetryPausesMs), std::end(DownloadRetryPausesMs))
    , m_currentVersion(std::move(currentVersion))
{
    // 两个 manager 起初都使用系统代理，与 m_networkProxy、m_probeNetworkProxy 的默认值一致。
    m_network->setProxyFactory(new SystemProxyFactory);
    m_probeNetwork->setProxyFactory(new SystemProxyFactory);
    m_publicProbes.network = m_probeNetwork;
    m_downloadProbes.network = m_network;
}

UpdateService::~UpdateService()
{
    // 下载进行中（进度框从开始下载一直开到下载结束，含测速和重试间隔）程序退出：.part 不留在磁盘上。
    // 只看指针是否为空，不碰进度框本身（它可能已随父窗口销毁）。成功时 .part 早已改名为安装包。
    m_partFile.close();
    if (m_progress && !m_downloadPath.isEmpty()) QFile::remove(partPath());
}

void UpdateService::checkForUpdates(const UpdateSources &sources, CheckMode mode, const UpdateProxy &proxy)
{
    if (m_busy) {
        emit advisory(tr("正在检查更新"), StatusNoteMs);
        return;
    }
    m_mode = mode;
    m_sources = sources;
    m_manifestViaMirror = sources.manifestViaMirror;
    m_fallbackUsed = false;
    m_busy = true;
    m_stallAborted = false;
    // 这次检查的全部请求都经 m_network。刚才还不忙，上一次检查的请求都已结束，这时换代理是安全的。
    if (!configureUpdateProxy(m_network, &m_networkProxy, proxy)) {
        failCheck();
        return;
    }
    if (!isAllowedUpdateUrl(sources.manifest)) {
        logUpdateProblem(QStringLiteral("manifest URL is not an allowed update URL"));
        if (!tryManifestFallback()) failCheck();
        return;
    }
    logUpdateProblem(QStringLiteral("check %1 as %2")
                         .arg(safeUrl(sources.manifest), m_currentVersion));
    requestManifest(sources.manifest, tr("正在检查更新"));
}

void UpdateService::requestManifest(const QUrl &url, const QString &statusText)
{
    // 自动线路的直连只给 5 秒：直连不通时别让用户干等，尽快换镜像。
    const bool directWithFallback = !m_fallbackUsed && !m_sources.fallbackManifest.isEmpty();
    const int timeoutMs = directWithFallback ? AutoDirectManifestTimeoutMs : ManifestTimeoutMs;
    // 状态栏只有一格，后发的会盖掉前面的：回退时直接显示「已改用镜像线路」，不再补一句「正在检查更新」。
    emit advisory(statusText, timeoutMs + StatusNoteMs);
    QNetworkRequest request = httpsRequest(url, QStringLiteral("QQCom-plus/%1").arg(m_currentVersion),
                                           timeoutMs);
    // contents 接口按 Accept 决定返回 JSON 还是网页。不声明的话解出来的不是清单。
    request.setRawHeader("Accept", "application/json");
    m_reply = m_network->get(request);
    armStallTimer(timeoutMs);
    connect(m_reply, &QNetworkReply::finished, this, [this] {
        QNetworkReply *reply = m_reply;
        m_reply = nullptr;
        stopStallTimer();
        if (!reply) return;
        handleManifest(reply);
        reply->deleteLater();
    });
}

bool UpdateService::tryManifestFallback()
{
    if (m_fallbackUsed || m_sources.fallbackManifest.isEmpty()) return false;
    m_fallbackUsed = true;
    if (!isAllowedUpdateUrl(m_sources.fallbackManifest)) {
        logUpdateProblem(QStringLiteral("fallback manifest URL is not an allowed update URL"));
        return false;
    }
    m_manifestViaMirror = true;
    logUpdateProblem(QStringLiteral("direct manifest failed, retry via mirror %1")
                         .arg(safeUrl(m_sources.fallbackManifest)));
    requestManifest(m_sources.fallbackManifest, tr("已改用镜像线路"));
    return true;
}

void UpdateService::failCheck()
{
    logUpdateProblem(QStringLiteral("check failed"));
    const bool automatic = m_mode == CheckMode::Automatic;
    fail(automatic ? tr("检查更新失败") : tr("检查更新失败。"), automatic);
    emit checkCompleted(tr("检查更新失败"));
}

void UpdateService::handleManifest(QNetworkReply *reply)
{
    if (reply->error() != QNetworkReply::NoError || !isAllowedUpdateUrl(reply->url())) {
        logReplyProblem(reply, m_stallAborted);
        m_stallAborted = false;
        if (!tryManifestFallback()) failCheck();
        return;
    }
    m_stallAborted = false;

    UpdateOffer offer;
    QString reason;
    const ManifestStatus status = evaluateUpdateManifest(unwrapManifestBody(reply->readAll()),
                                                         m_currentVersion, &offer, &reason);
    if (status == ManifestStatus::NotNewer) {
        m_busy = false;
        logUpdateProblem(QStringLiteral("manifest not newer than %1").arg(m_currentVersion));
        emit advisory(tr("已是最新版本"), StatusNoteMs);
        emit checkCompleted(tr("已是最新版本"));
        if (m_mode == CheckMode::Manual)
            showNotice(QMessageBox::Information, tr("已是最新版本。"));
        return;
    }
    if (status != ManifestStatus::UpdateAvailable) {
        logUpdateProblem(reason);
        // 镜像可能返回 200 的拦截页：直连拿到的垃圾同样值得换线路再试一次。
        if (!tryManifestFallback()) failCheck();
        return;
    }

    logUpdateProblem(QStringLiteral("manifest offers %1 size %2")
                         .arg(offer.version)
                         .arg(offer.size));
    // 经镜像取得清单时，状态栏在确认框弹出前保留镜像提示，不清空。
    if (m_fallbackUsed)
        emit advisory(tr("已改用镜像线路"), StatusNoteMs);
    else if (m_manifestViaMirror)
        emit advisory(tr("更新信息来自镜像 %1").arg(mirrorDisplayName(m_sources.mirrorPrefix)), StatusNoteMs);
    else
        emit advisory(QString(), 1);
    emit checkCompleted(tr("发现新版本 %1").arg(offer.version));
    if (!m_acceptWithoutPrompt) {
        const QString text = tr("发现新版本 %1（%2）。是否现在更新？")
                                 .arg(offer.version, formatSize(offer.size));
        QWidget *host = qobject_cast<QWidget *>(parent());
        QMessageBox box(QMessageBox::Information, tr("发现新版本"), text,
                        QMessageBox::Yes | QMessageBox::No, host ? host : QApplication::activeWindow());
        // 补充说明里有清单给的内容（清单可能经镜像转发），按纯文本显示，不当富文本解释。
        box.setTextFormat(Qt::PlainText);
        const QString details = updatePromptDetails(m_manifestViaMirror, m_sources.mirrorPrefix, offer.notesUrl);
        if (!details.isEmpty()) box.setInformativeText(details);
        if (box.exec() != QMessageBox::Yes) {
            logUpdateProblem(QStringLiteral("offer %1 declined by user").arg(offer.version));
            m_busy = false;
            return;
        }
        logUpdateProblem(QStringLiteral("offer %1 confirmed by user").arg(offer.version));
    } else {
        logUpdateProblem(QStringLiteral("offer %1 accepted automatically").arg(offer.version));
    }
    startDownload(offer);
}

void UpdateService::probeMirror(const QString &prefix)
{
    // 先摘掉旧指针再 abort：abort 会同步触发 finished，处理函数靠指针不等判断它已过期。
    if (m_probeReply) {
        QNetworkReply *stale = m_probeReply;
        m_probeReply = nullptr;
        stale->abort();
    }
    const QString normalized = normalizeMirrorPrefix(prefix);
    if (normalized.isEmpty()) {
        emit mirrorProbed(prefix, false, 0, tr("地址无效"));
        return;
    }
    m_probePrefix = normalized;
    m_probeClock.start();
    if (!m_mirrorProbeNetwork) {
        m_mirrorProbeNetwork = new QNetworkAccessManager(this);
        m_mirrorProbeNetwork->setProxyFactory(new SystemProxyFactory);
    }
    m_probeReply = m_mirrorProbeNetwork->get(
        httpsRequest(applyMirror(normalized, QUrl(QString::fromLatin1(RawManifestUrl))),
                     QStringLiteral("QQCom-plus/%1").arg(m_currentVersion), ManifestTimeoutMs));
    connect(m_probeReply, &QNetworkReply::finished, this, [this] {
        auto *reply = qobject_cast<QNetworkReply *>(sender());
        if (!reply) return;
        if (reply == m_probeReply) {
            m_probeReply = nullptr;
            finishProbe(reply);
        }
        reply->deleteLater();
    });
}

void UpdateService::finishProbe(QNetworkReply *reply)
{
    const int elapsed = int(m_probeClock.elapsed());
    QString message;
    if (reply->error() != QNetworkReply::NoError || !isAllowedUpdateUrl(reply->url())) {
        logReplyProblem(reply, false);
        message = tr("连接失败");
    } else if (evaluateUpdateManifest(unwrapManifestBody(reply->readAll()), m_currentVersion, nullptr)
               == ManifestStatus::Rejected) {
        message = tr("返回的不是更新信息");
    }
    logUpdateProblem(QStringLiteral("probe %1 %2 ms %3")
                         .arg(safeUrl(QUrl(m_probePrefix)))
                         .arg(elapsed)
                         .arg(message.isEmpty() ? QStringLiteral("ok") : QStringLiteral("failed")));
    emit mirrorProbed(m_probePrefix, message.isEmpty(), elapsed, message);
}

void UpdateService::setDirectProbeUrl(const QUrl &url)
{
    m_directProbeUrl = url;
}

void UpdateService::probeSources(const QStringList &prefixes, int timeoutMs, const UpdateProxy &proxy)
{
    // 先取消上一轮再换代理：上一轮的请求都已 abort，测速用的 manager 上没有未完成的请求。
    cancelSourceProbes(m_publicProbes);
    if (!configureUpdateProxy(m_probeNetwork, &m_probeNetworkProxy, proxy)) {
        // 自定义代理没填全：一个请求都不发，每项按连接失败报。
        const int roundId = m_publicProbes.id;
        for (const QString &prefix : prefixes) {
            emit sourceProbed(prefix, false, 0, tr("连接失败"));
            if (roundId != m_publicProbes.id) return; // 槽里又开了新一轮
        }
        emit sourceProbesFinished();
        return;
    }
    startSourceProbes(m_publicProbes, prefixes, timeoutMs);
}

void UpdateService::cancelSourceProbes(SourceProbeRound &round)
{
    ++round.id;
    round.left = 0;
    const QList<QNetworkReply *> stale = std::exchange(round.replies, {});
    for (QNetworkReply *reply : stale) {
        // 先断开再 abort：被取消的请求不再发任何信号。
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
}

void UpdateService::startSourceProbes(SourceProbeRound &round, const QStringList &prefixes, int timeoutMs)
{
    cancelSourceProbes(round);
    const int roundId = round.id;
    if (prefixes.isEmpty()) {
        completeSourceProbes(round);
        return;
    }
    round.left = int(prefixes.size());
    QStringList invalid;
    for (const QString &prefix : prefixes) {
        // 空串是 GitHub 直连；其余前缀要先通过规范化。
        const QString normalized = prefix.isEmpty() ? QString() : normalizeMirrorPrefix(prefix);
        const QUrl url = prefix.isEmpty()
                             ? m_directProbeUrl
                             : applyMirror(normalized, QUrl(QString::fromLatin1(RawManifestUrl)));
        if ((!prefix.isEmpty() && normalized.isEmpty()) || !isAllowedUpdateUrl(url)) {
            invalid << prefix;
            continue;
        }
        QNetworkReply *reply = round.network->get(
            httpsRequest(url, QStringLiteral("QQCom-plus/%1").arg(m_currentVersion), timeoutMs));
        round.replies << reply;
        // 单项超时：到点就掐断，不等 Qt 自己的传输超时。
        auto *timer = new QTimer(reply);
        timer->setSingleShot(true);
        connect(timer, &QTimer::timeout, reply, [reply] {
            reply->setProperty("probeTimedOut", true);
            reply->abort();
        });
        timer->start(timeoutMs);
        QElapsedTimer clock;
        clock.start();
        connect(reply, &QNetworkReply::finished, this, [this, &round, reply, prefix, clock] {
            finishSourceProbe(round, reply, prefix, clock.elapsed());
        });
    }
    for (const QString &prefix : invalid) {
        logUpdateProblem(QStringLiteral("source probe %1 invalid address")
                             .arg(prefix.isEmpty() ? QStringLiteral("direct") : safeUrl(QUrl(prefix))));
        --round.left;
        reportSourceProbe(round, prefix, false, 0, tr("地址无效"));
        if (roundId != round.id) return; // 槽里又开了新一轮
    }
    if (round.left == 0) completeSourceProbes(round);
}

void UpdateService::finishSourceProbe(SourceProbeRound &round, QNetworkReply *reply, const QString &prefix,
                                      qint64 elapsedMs)
{
    const int roundId = round.id;
    round.replies.removeOne(reply);
    reply->deleteLater();
    if (auto *timer = reply->findChild<QTimer *>()) timer->stop();
    QString message;
    QString reason;
    if (reply->property("probeTimedOut").toBool() || reply->error() == QNetworkReply::TimeoutError) {
        message = tr("连接超时");
        reason = QStringLiteral("timeout");
    } else if (reply->error() != QNetworkReply::NoError || !isAllowedUpdateUrl(reply->url())) {
        logReplyProblem(reply, false);
        message = tr("连接失败");
        reason = QStringLiteral("error");
    } else if (evaluateUpdateManifest(unwrapManifestBody(reply->readAll()), m_currentVersion, nullptr)
               == ManifestStatus::Rejected) {
        message = tr("返回的不是更新信息");
        reason = QStringLiteral("not a manifest");
    }
    const bool ok = message.isEmpty();
    logUpdateProblem(QStringLiteral("source probe %1 %2 ms %3")
                         .arg(prefix.isEmpty() ? QStringLiteral("direct") : safeUrl(QUrl(prefix)))
                         .arg(elapsedMs)
                         .arg(ok ? QStringLiteral("ok") : QStringLiteral("failed (%1)").arg(reason)));
    --round.left;
    reportSourceProbe(round, prefix, ok, int(elapsedMs), message);
    if (roundId != round.id) return; // 槽里又开了新一轮
    if (round.left == 0) completeSourceProbes(round);
}

void UpdateService::reportSourceProbe(SourceProbeRound &round, const QString &prefix, bool ok, int elapsedMs,
                                      const QString &message)
{
    if (&round == &m_downloadProbes) {
        // 下载前测速只记自己的结果（不可用记 -1），不发公开信号。
        (prefix.isEmpty() ? m_downloadProbeDirectMs : m_downloadProbeMirrorMs) = ok ? elapsedMs : -1;
        return;
    }
    emit sourceProbed(prefix, ok, elapsedMs, message);
}

void UpdateService::completeSourceProbes(SourceProbeRound &round)
{
    if (&round == &m_downloadProbes) {
        finishDownloadProbe();
        return;
    }
    emit sourceProbesFinished();
}

void UpdateService::beginDownloadProbe()
{
    m_probingForDownload = true;
    m_downloadProbeDirectMs = -1;
    m_downloadProbeMirrorMs = -1;
    logUpdateProblem(QStringLiteral("download probe direct and %1").arg(safeUrl(QUrl(m_sources.mirrorPrefix))));
    emit advisory(tr("正在比较 GitHub 与镜像的速度…"), DownloadProbeTimeoutMs + StatusNoteMs);
    startSourceProbes(m_downloadProbes, {QString(), m_sources.mirrorPrefix}, DownloadProbeTimeoutMs);
}

void UpdateService::finishDownloadProbe()
{
    m_probingForDownload = false;
    emit advisory(QString(), 1);
    if (m_userCanceledDownload || !m_progress) return;
    m_downloadPrefixes = autoDownloadPrefixes(m_sources.mirrorPrefix, m_downloadProbeDirectMs,
                                              m_downloadProbeMirrorMs, DownloadMaxAttempts);
    QStringList names;
    for (const QString &prefix : m_downloadPrefixes)
        names << (prefix.isEmpty() ? QStringLiteral("direct") : mirrorDisplayName(prefix));
    const auto ms = [](int value) {
        return value < 0 ? QStringLiteral("unavailable") : QStringLiteral("%1 ms").arg(value);
    };
    logUpdateProblem(QStringLiteral("download order direct %1, mirror %2: %3")
                         .arg(ms(m_downloadProbeDirectMs), ms(m_downloadProbeMirrorMs))
                         .arg(names.join(QStringLiteral(", "))));
    beginDownloadAttempt();
}

void UpdateService::setAcceptUpdatesWithoutPrompt(bool accept)
{
    m_acceptWithoutPrompt = accept;
}

void UpdateService::setDownloadTimingsForTest(int stallMs, const QList<int> &retryPausesMs)
{
    // 卡住时长不到 1 ms 时不改：0 会让计时器一开始就触发。重试间隔里的负数按 0。
    if (stallMs >= 1) m_downloadStallMs = stallMs;
    m_retryPausesMs.clear();
    for (const int pause : retryPausesMs) m_retryPausesMs << qMax(0, pause);
}

void UpdateService::startDownload(const UpdateOffer &offer)
{
    const QString root = QStandardPaths::writableLocation(QStandardPaths::TempLocation)
                         + QStringLiteral("/QQCom-plus-update/") + offer.version;
    // 新的一次下载：尝试次数和累计数都从 0 算。先定好路径，下面放弃时只清理这一次的文件。
    m_partFile.close();
    m_downloadPath = root + QStringLiteral("/QQCom-plus-%1-win64.zip").arg(offer.version);
    m_partFile.setFileName(partPath());
    m_downloadAttempt = 0;
    m_bytesReceived = 0;
    if (!QDir().mkpath(root)) {
        failOnPackageFile(QStringLiteral("open failed: cannot create the folder %1").arg(QDir::toNativeSeparators(root)));
        return;
    }
    // 以前留下的 .part 和安装包都不沿用，这一次从 0 开始。删不掉（被别的程序占着）就没法从 0 开始，
    // 就此放弃，不接着旧内容下。
    for (const QString &path : {partPath(), m_downloadPath}) {
        QFile stale(path);
        if (stale.exists() && !stale.remove()) {
            failOnPackageFile(QStringLiteral("remove failed: ") + stale.errorString());
            return;
        }
    }
    m_expectedSize = offer.size;
    m_expectedSha256 = offer.sha256;
    m_offer = offer;
    m_lastPackagePrefix.clear();
    m_downloadPrefixes.clear();
    m_userCanceledDownload = false;
    m_bytesTotal = offer.size;
    logUpdateProblem(QStringLiteral("download start %1 size %2 log %3")
                         .arg(safeUrl(offer.packageUrl))
                         .arg(offer.size)
                         .arg(updateLogPath()));

    QWidget *host = qobject_cast<QWidget *>(parent());
    m_progress = new QProgressDialog(tr("正在下载更新"), tr("取消"), 0, 100,
                                     host ? host : QApplication::activeWindow());
    m_progress->setWindowTitle(tr("QQCom-plus 更新"));
    // 只挡住主窗口，不挡住整个进程。不 exec()，事件循环仍能处理超时和取消。
    m_progress->setWindowModality(Qt::WindowModal);
    m_progress->setAutoClose(false);
    m_progress->setAutoReset(false);
    m_progress->setMinimumDuration(0);
    connect(m_progress, &QProgressDialog::canceled, this, [this] {
        logUpdateProblem(QStringLiteral("download canceled received %1").arg(m_bytesReceived));
        m_userCanceledDownload = true;
        stopStallTimer();
        stopDownloadWatch();
        if (m_retryTimer) m_retryTimer->stop();
        // 取消发生在下载前测速阶段：停掉测速，后面不会再开始下载。
        if (m_probingForDownload) {
            m_probingForDownload = false;
            cancelSourceProbes(m_downloadProbes); // 只取消下载这一轮，对外的测速不受影响
            emit advisory(QString(), 1);
        }
        m_stallAborted = false;
        if (m_download) {
            // abort() 同步发出 finished，finishDownload 按用户取消收尾。
            m_download->abort();
            return;
        }
        closeDownloadProgress();
        discardDownload();
        m_busy = false;
    });
    // 自动线路（有回退清单即自动线路）且镜像可用：先测一次 GitHub 与镜像的速度再定下载顺序。
    // 测速期间进度框以忙碌状态显示，用户可以取消。总是用镜像、只连 GitHub 不测速。
    if (!m_sources.mirrorPrefix.isEmpty() && !m_sources.fallbackManifest.isEmpty()) {
        m_progress->setRange(0, 0);
        m_progress->setLabelText(tr("正在比较 GitHub 与镜像的速度…"));
        m_progress->show();
        m_progress->raise();
        beginDownloadProbe();
        return;
    }
    beginDownloadAttempt();
}

void UpdateService::beginDownloadAttempt()
{
    if (m_userCanceledDownload || !m_progress) return;
    ++m_downloadAttempt;
    // 下载前测速时进度框写着比较速度；第一次尝试开始就换回下载文案（重试另有文案）。
    if (m_downloadAttempt == 1) m_progress->setLabelText(tr("正在下载更新"));
    m_fileFailure.clear();
    m_downloadOversize = false;
    m_stallAborted = false;
    m_resumeMismatch = false;
    m_resumeWrongLength = false;
    m_resumeFrom = 0;
    m_nextProgressLog = 0;
    m_lastByteMs = QDateTime::currentMSecsSinceEpoch();
    // 安装包走哪条线路跟着清单的取得方式；重试时前缀变了就提示一次。
    // 自动线路测过速就按测速定好的顺序，其余线路沿用原规则。
    const QString packagePrefix = m_downloadPrefixes.isEmpty()
                                      ? packagePrefixForAttempt(m_sources, m_manifestViaMirror, m_downloadAttempt)
                                      : m_downloadPrefixes.value(m_downloadAttempt - 1);
    const QUrl packageUrl = applyMirror(packagePrefix, m_offer.packageUrl);
    if (m_downloadAttempt > 1 && packagePrefix != m_lastPackagePrefix) {
        logUpdateProblem(QStringLiteral("download route changed to %1")
                             .arg(packagePrefix.isEmpty() ? QStringLiteral("direct")
                                                          : safeUrl(QUrl(packagePrefix))));
        if (!packagePrefix.isEmpty()) emit advisory(tr("已改用镜像线路"), StatusNoteMs);
    }
    m_lastPackagePrefix = packagePrefix;
    logUpdateProblem(QStringLiteral("download attempt %1/%2 %3")
                         .arg(m_downloadAttempt)
                         .arg(DownloadMaxAttempts)
                         .arg(safeUrl(packageUrl)));
    // 前几次尝试留在 .part 里的字节从这里接着下。比清单大小还大就不是这个安装包，丢掉从 0 下。
    qint64 resumeFrom = QFileInfo(partPath()).size();
    if (resumeFrom > m_expectedSize) {
        QFile::remove(partPath());
        resumeFrom = 0;
    }
    m_bytesReceived = resumeFrom;
    if (resumeFrom == m_expectedSize) {
        // 上一次收全了才出错（例如应答声明的长度更长）：不再请求，直接改名并校验。
        noteDownloadBytes(resumeFrom, m_expectedSize);
        updateDownloadProgress(resumeFrom, m_expectedSize);
        completeDownload();
        return;
    }
    // 接上镜像前缀后的地址同样要过白名单。不合格就算这一次失败，走同样的重试与失败路径，不发请求。
    if (!isAllowedUpdateUrl(packageUrl)) {
        logUpdateProblem(QStringLiteral("package URL is not an allowed update URL"));
        if (m_downloadAttempt < DownloadMaxAttempts) {
            scheduleDownloadRetry(QStringLiteral("disallowed URL"));
            return;
        }
        giveUpDownload(QStringLiteral("disallowed URL"), tr("下载失败。"));
        return;
    }
    // 续传不带 If-Range，换了线路也照样接着下：最后由大小和 SHA-256 把关，对不上就从 0 重下。
    if (resumeFrom > 0)
        logUpdateProblem(QStringLiteral("download resume from %1").arg(resumeFrom));
    if (!openPartFile(resumeFrom > 0)) {
        failOnPackageFile(QStringLiteral("open failed: ") + m_partFile.errorString());
        return;
    }
    m_resumeFrom = resumeFrom;

    // 每次尝试一个新的 PackageDownload。各个槽只认当前这一个，上一次尝试的对象发来什么都不管。
    auto *download = new PackageDownload(this);
    m_download = download;
    connect(download, &PackageDownload::redirected, this, [this, download](const QUrl &url) {
        if (download != m_download) return;
        logUpdateProblem(QStringLiteral("redirect %1").arg(safeUrl(url)));
    });
    // 最终应答的应答头收完时（第一段正文之前）决定续传是否被接受，之后才写正文。
    connect(download, &PackageDownload::responseStarted, this,
            [this, download](int httpStatus, qint64, qint64 totalSize) {
        if (download != m_download) return;
        logUpdateProblem(QStringLiteral("response HTTP %1 %2").arg(httpStatus).arg(safeUrl(download->url())));
        if (m_resumeFrom <= 0) return;
        if (httpStatus == 206) {
            // 起点和到结尾 PackageDownload 已经核对过；总长不是清单大小时 .part 对不上这个文件。
            if (totalSize != m_expectedSize) {
                m_resumeMismatch = true;
                download->abort();
            }
            return;
        }
        if (httpStatus != 200) return;
        // 带了 Range 却回 200，长度又不是清单大小：多半是镜像的拦截页或别的文件，不能拿它换掉已收的部分。
        // 不清空 .part，中断这一次（按 error 失败），下一次接着续传。
        if (totalSize >= 0 && totalSize != m_expectedSize) {
            m_resumeWrongLength = true;
            download->abort();
            return;
        }
        // 服务器不支持续传，整份重发（长度等于清单大小，或不知道长度）：清空 .part 从头写，累计数从 0 算。
        logUpdateProblem(QStringLiteral("download resume refused (HTTP %1), restarting from 0").arg(httpStatus));
        if (!openPartFile(false)) {
            m_fileFailure = QStringLiteral("open failed: ") + m_partFile.errorString();
            download->abort();
            return;
        }
        m_nextProgressLog = 0;
        noteDownloadBytes(0, m_expectedSize);
        updateDownloadProgress(0, m_expectedSize);
    });
    connect(download, &PackageDownload::bodyReceived, this, [this, download](const QByteArray &chunk) {
        if (download != m_download || !m_partFile.isOpen()) return;
        // 正文比清单给的大小还长就不是这个安装包：这一段不写，马上中断，对方再多发也占不了磁盘。
        // 累计数从 .part 已有的字节算起，续传时也一样。
        const qint64 received = m_bytesReceived + chunk.size();
        if (received > m_expectedSize) {
            m_downloadOversize = true;
            download->abort();
            return;
        }
        if (m_partFile.write(chunk) != chunk.size()) {
            m_fileFailure = QStringLiteral("write failed: ") + m_partFile.errorString();
            download->abort();
            return;
        }
        armStallTimer(m_downloadStallMs);
        noteDownloadBytes(received, m_expectedSize);
        updateDownloadProgress(received, m_expectedSize);
    });
    connect(download, &PackageDownload::finished, this, [this, download](bool ok, const QString &error) {
        // 取消、卡住和超长时由 abort() 同步发出，那时还在发起中断的函数里：先摘掉指针，再收尾。
        if (download != m_download) return;
        m_download = nullptr;
        stopStallTimer();
        download->deleteLater();
        finishDownload(download, ok, error);
    });
    PackageDownload::Request request;
    request.url = packageUrl;
    request.userAgent = QStringLiteral("QQCom-plus/%1").arg(m_currentVersion).toUtf8();
    request.resumeFrom = m_resumeFrom;
    // 沿用这次检查开始时的代理设置，每建一条连接（含跳转）决定一次。自定义代理连不上就失败，不改为直连。
    request.proxyFor = [proxy = m_networkProxy](const QUrl &url) { return socketProxyFor(proxy, url); };
    request.urlAllowed = isAllowedUpdateUrl;
    // 连接在回到事件循环后才开始。连接、握手和等应答头时没有任何信号，卡在这几步也由这里开始的计时发现。
    download->start(request);
    armStallTimer(m_downloadStallMs);
    if (!m_watchTimer) {
        m_watchTimer = new QTimer(this);
        m_watchTimer->setInterval(5 * 1000);
        connect(m_watchTimer, &QTimer::timeout, this, &UpdateService::logDownloadWatch);
    }
    m_watchTimer->start();
    noteDownloadBytes(m_resumeFrom, m_expectedSize);
    updateDownloadProgress(m_resumeFrom, m_expectedSize);
    m_progress->show();
    m_progress->raise();
}

void UpdateService::scheduleDownloadRetry(const QString &reason)
{
    if (m_userCanceledDownload || m_downloadAttempt >= DownloadMaxAttempts) return;
    logUpdateProblem(QStringLiteral("retry %1/%2 after %3 received %4")
                         .arg(m_downloadAttempt + 1)
                         .arg(DownloadMaxAttempts)
                         .arg(reason)
                         .arg(m_bytesReceived));
    if (m_progress) {
        m_progress->setLabelText(tr("连接中断，正在重新下载（第 %1/%2 次）")
                                     .arg(m_downloadAttempt + 1)
                                     .arg(DownloadMaxAttempts));
    }
    if (!m_retryTimer) {
        m_retryTimer = new QTimer(this);
        m_retryTimer->setSingleShot(true);
        connect(m_retryTimer, &QTimer::timeout, this, &UpdateService::beginDownloadAttempt);
    }
    // 第 k 次之前等 m_retryPausesMs[k - 2]，列表不够长时沿用最后一项。
    const qsizetype index = qMin<qsizetype>(m_downloadAttempt - 1, m_retryPausesMs.size() - 1);
    m_retryTimer->start(index >= 0 ? m_retryPausesMs.at(index) : 0);
}

void UpdateService::closeDownloadProgress()
{
    if (!m_progress) return;
    // 关掉进度框会发出 canceled。挡住这个信号，避免超时或重试被当成用户取消。
    const QSignalBlocker blocker(m_progress);
    m_progress->close();
    m_progress->deleteLater();
    m_progress = nullptr;
}

void UpdateService::noteDownloadBytes(qint64 received, qint64 total)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (received != m_bytesReceived) m_lastByteMs = now;
    m_bytesReceived = received;
    if (total > 0) m_bytesTotal = total;
    if (m_nextProgressLog > 0 && received < m_nextProgressLog) return;
    logUpdateProblem(QStringLiteral("progress %1/%2").arg(received).arg(m_bytesTotal));
    constexpr qint64 step = 1024 * 1024;
    m_nextProgressLog = (received / step + 1) * step;
}

void UpdateService::logDownloadWatch()
{
    const qint64 idleMs = QDateTime::currentMSecsSinceEpoch() - m_lastByteMs;
    logUpdateProblem(QStringLiteral("watch received %1/%2 idle %3 ms")
                         .arg(m_bytesReceived)
                         .arg(m_bytesTotal)
                         .arg(idleMs));
}

void UpdateService::stopDownloadWatch()
{
    if (m_watchTimer) m_watchTimer->stop();
}

void UpdateService::updateDownloadProgress(qint64 received, qint64 total)
{
    if (!m_progress) return;
    const qint64 denominator = total > 0 ? total : m_expectedSize;
    // 不调用 QProgressDialog::setValue()：它在模态时会 processEvents()。这里通常正处在下载连接的
    // readyRead 里（bodyReceived 是在其中同步发出的），套接字不会递归发 readyRead，嵌套事件循环期间
    // 收进缓冲的数据就没有通知，下载会停住。所以直接设进度条的值。
    QProgressBar *bar = m_progress->findChild<QProgressBar *>();
    const QString caption = m_downloadAttempt > 1
                                ? tr("正在重新下载（第 %1/%2 次）").arg(m_downloadAttempt).arg(DownloadMaxAttempts)
                                : tr("正在下载更新");
    if (denominator > 0) {
        const int percent = int(std::min<qint64>(99, received * 100 / denominator));
        m_progress->setRange(0, 100);
        if (bar) bar->setValue(percent);
        m_progress->setLabelText(tr("%1\n%2 / %3")
                                     .arg(caption, formatSize(received), formatSize(denominator)));
        return;
    }
    m_progress->setRange(0, 0);
    m_progress->setLabelText(tr("%1\n已下载 %2").arg(caption, formatSize(received)));
}

void UpdateService::finishDownload(PackageDownload *download, bool ok, const QString &error)
{
    stopDownloadWatch();
    // 先关掉 .part：Windows 上打开着的文件删不掉，也改不了名。
    m_partFile.close();
    if (m_userCanceledDownload) {
        closeDownloadProgress();
        discardDownload();
        m_busy = false;
        return;
    }
    if (!m_fileFailure.isEmpty()) {
        failOnPackageFile(std::exchange(m_fileFailure, {}));
        return;
    }
    // 被中断时 PackageDownload 只说 "aborted"，原因看中断前记下的标记。
    const bool stalled = std::exchange(m_stallAborted, false);
    const bool oversize = std::exchange(m_downloadOversize, false);
    const bool rangeTotalWrong = std::exchange(m_resumeMismatch, false);
    const bool wrongLength = std::exchange(m_resumeWrongLength, false);
    const bool finalUrlAllowed = isAllowedUpdateUrl(download->url());
    // 这一次正常结束就去改名、校验，不论按长度、分块还是收到断开为止，也不论收到多少：
    // 比清单小的文件按校验不符处理（删掉，下一次从 0 下），不当成没收完留着续传。
    if (ok && finalUrlAllowed) {
        completeDownload();
        return;
    }
    const int httpStatus = download->httpStatus();
    const QString problem = oversize          ? QStringLiteral("body larger than the manifest size")
                            : rangeTotalWrong ? QStringLiteral("content range total is not the manifest size")
                            : wrongLength     ? QStringLiteral("content length is not the manifest size")
                            : !ok             ? error
                                              : QStringLiteral("final URL is not an allowed update URL");
    logPackageProblem(httpStatus, problem, stalled);
    // 这一次尝试本身失败（卡住、连接出错、地址不被允许）时 .part 留着，下一次接着下。续传的范围对不上（206 的范围
    // 不合格或总长不对、416）说明 .part 与服务器上的文件对不上；正文超长或最终地址不被允许说明来源不对，
    // 已收的部分也不可信。这几种都删掉 .part，下一次从 0 下。
    const bool resumeMismatch =
        m_resumeFrom > 0
        && (rangeTotalWrong
            || (!ok && (httpStatus == 416 || (httpStatus == 206 && error == PackageDownload::MalformedResponse))));
    if (resumeMismatch || oversize || (ok && !finalUrlAllowed)) QFile::remove(partPath());
    if (resumeMismatch) logUpdateProblem(QStringLiteral("download resume mismatch, restarting from 0"));
    // 起始地址或跳转目标不被允许，与接上镜像前缀后的地址不被允许是同一个原因。
    const bool disallowed =
        !ok && (error == PackageDownload::DisallowedUrl || error == PackageDownload::RedirectDisallowed);
    const QString reason = stalled      ? QStringLiteral("stall")
                           : disallowed ? QStringLiteral("disallowed URL")
                                        : QStringLiteral("error");
    if (m_downloadAttempt < DownloadMaxAttempts) {
        scheduleDownloadRetry(reason);
        return;
    }
    // 最后一次也失败了，可 .part 已经有清单大小那么多字节（例如收完了对方却迟迟不结束，被当成卡住）：
    // 照样改名并校验，不白白放弃。不被允许的地址那一次一个字节都不收，不在此列。
    if (!disallowed && QFileInfo(partPath()).size() == m_expectedSize) {
        completeDownload();
        return;
    }
    giveUpDownload(reason, tr("下载失败。"));
}

void UpdateService::completeDownload()
{
    // 这一次正常结束（或 .part 已有清单大小）：改名为安装包再校验，短了长了都由校验判定。改名不成按文件出错放弃。
    m_partFile.close();
    QFile::remove(m_downloadPath);
    QFile part(partPath());
    if (!part.rename(m_downloadPath)) {
        failOnPackageFile(QStringLiteral("rename failed: ") + part.errorString());
        return;
    }

    logUpdateProblem(QStringLiteral("download body received %1").arg(m_bytesReceived));
    const QString actualSha256 = fileSha256Hex(m_downloadPath);
    logUpdateProblem(QStringLiteral("package verify size expected %1 actual %2 sha256 expected %3 actual %4")
                         .arg(m_expectedSize)
                         .arg(QFileInfo(m_downloadPath).size())
                         .arg(QString::fromLatin1(m_expectedSha256.toHex()),
                              actualSha256.isEmpty() ? QStringLiteral("unreadable") : actualSha256));
    if (!packageFileMatches(m_downloadPath, m_expectedSize, m_expectedSha256)) {
        // 安装包和 .part 都删掉：下一次从 0 下，不带 Range。
        discardDownload();
        logUpdateProblem(QStringLiteral("package size or SHA-256 mismatch"));
        if (m_downloadAttempt < DownloadMaxAttempts) {
            scheduleDownloadRetry(QStringLiteral("mismatch"));
            return;
        }
        giveUpDownload(QStringLiteral("mismatch"), tr("更新文件不完整，已取消安装。"));
        return;
    }

    const QString script = updaterScriptPath();
    if (script.isEmpty()) {
        discardDownload();
        logUpdateProblem(QStringLiteral("updater script missing"));
        closeDownloadProgress();
        fail(tr("无法完成更新。"));
        return;
    }
    QStringList args = {QStringLiteral("-NoProfile"), QStringLiteral("-ExecutionPolicy"),
                        QStringLiteral("Bypass"), QStringLiteral("-WindowStyle"),
                        QStringLiteral("Hidden"), QStringLiteral("-File"), script,
                        QStringLiteral("-ProcessId"), QString::number(QCoreApplication::applicationPid()),
                        QStringLiteral("-Package"), m_downloadPath,
                        QStringLiteral("-InstallDir"), QCoreApplication::applicationDirPath(),
                        QStringLiteral("-Restart"), QCoreApplication::applicationFilePath()};
    const QString logOverride = qEnvironmentVariable("QQCOM_UPDATE_LOG");
    if (!logOverride.isEmpty()) args << QStringLiteral("-LogPath") << logOverride;
    const QString userDataOverride = qEnvironmentVariable("QQCOM_UPDATE_USER_DATA");
    if (!userDataOverride.isEmpty()) args << QStringLiteral("-UserDataDir") << userDataOverride;
    logUpdateProblem(QStringLiteral("package ok, starting updater"));
    if (!QProcess::startDetached(QStringLiteral("powershell.exe"), args)) {
        discardDownload();
        logUpdateProblem(QStringLiteral("failed to start updater"));
        closeDownloadProgress();
        fail(tr("无法完成更新。"));
        return;
    }
    closeDownloadProgress();
    m_busy = false;
    qApp->quit();
}

void UpdateService::failOnPackageFile(const QString &problem)
{
    giveUpDownload(QStringLiteral("write failed"), tr("无法保存更新文件。"), problem);
}

void UpdateService::giveUpDownload(const QString &reason, const QString &message, const QString &fileProblem)
{
    // 先删掉已下的部分再记日志：磁盘满时先腾出地方，下面几行才写得进去。
    discardDownload();
    if (!fileProblem.isEmpty()) logUpdateProblem(QStringLiteral("package file ") + fileProblem);
    logUpdateProblem(QStringLiteral("download failed after %1 attempts (%2)").arg(m_downloadAttempt).arg(reason));
    closeDownloadProgress();
    fail(message);
}

void UpdateService::discardDownload()
{
    m_partFile.close();
    if (m_downloadPath.isEmpty()) return;
    QFile::remove(partPath());
    QFile::remove(m_downloadPath);
}

QString UpdateService::partPath() const
{
    return m_downloadPath + QStringLiteral(".part");
}

bool UpdateService::openPartFile(bool append)
{
    m_partFile.close();
    // 不经缓冲：每段正文直接写进文件，写不进去在这一段的 write() 上就知道，不会拖到关闭时才发现。
    return m_partFile.open(QIODevice::WriteOnly | QIODevice::Unbuffered
                           | (append ? QIODevice::Append : QIODevice::Truncate));
}

void UpdateService::armStallTimer(int milliseconds)
{
    if (!m_stallTimer) {
        m_stallTimer = new QTimer(this);
        m_stallTimer->setSingleShot(true);
        connect(m_stallTimer, &QTimer::timeout, this, &UpdateService::abortStalledTransfer);
    }
    // 已经判定卡住并中断：之后再有进度也不重新计时，标记留给结束处理按卡住记，
    // 不会被当成普通错误。标记由结束处理或下一次请求开始时清除。
    if (m_stallAborted) return;
    m_stallTimer->start(milliseconds);
}

void UpdateService::stopStallTimer()
{
    if (m_stallTimer) m_stallTimer->stop();
}

void UpdateService::abortStalledTransfer()
{
    const qint64 idleMs = QDateTime::currentMSecsSinceEpoch() - m_lastByteMs;
    logUpdateProblem(QStringLiteral("stall abort received %1/%2 idle %3 ms")
                         .arg(m_bytesReceived)
                         .arg(m_bytesTotal)
                         .arg(idleMs));
    // 先记下原因再中断：两边的 abort() 都同步走到结束处理。检查阶段在途的是清单请求，
    // 下载阶段是安装包连接，同一时刻只有一个。
    m_stallAborted = true;
    if (m_reply) m_reply->abort();
    else if (m_download) m_download->abort();
}

void UpdateService::fail(const QString &message, bool quietOnAutomatic)
{
    m_busy = false;
    stopStallTimer();
    stopDownloadWatch();
    if (quietOnAutomatic && m_mode == CheckMode::Automatic) {
        emit advisory(message, StatusNoteMs);
        return;
    }
    emit advisory(QString(), 1);
    showNotice(QMessageBox::Warning, message);
}

bool UpdateService::removeLegacyNotes(const QString &directory)
{
    const QDir dir(directory);
    const QString current = QStringLiteral("更新记录.md");
    const QString legacy = dir.filePath(QStringLiteral("固件") + current);
    // 只在新名字那份已经在位时才删：没升级过的旧目录里，旧名字那份还是唯一的更新记录。
    if (!QFileInfo(dir.filePath(current)).isFile() || !QFileInfo(legacy).isFile()) return false;
    // 文件名很普通，用户可能把别的项目的同名文档放在这里：开头是本程序更新记录的标题才认。
    {
        QFile file(legacy);
        if (!file.open(QIODevice::ReadOnly)) return false;
        QByteArray head = file.read(256);
        if (head.startsWith("\xEF\xBB\xBF")) head.remove(0, 3);
        if (!head.trimmed().startsWith("# QQCom-plus-")) return false;
    }
    // 删不掉（只读、被占用）就留着，下次启动再试；不记日志，免得每次启动都多一行。
    if (!QFile::remove(legacy)) return false;
    logUpdateProblem(QStringLiteral("legacy notes removed"));
    return true;
}

QString UpdateService::updaterScriptPath() const
{
    const QStringList candidates = {
        QCoreApplication::applicationDirPath() + QStringLiteral("/qqcom-plus-updater.ps1"),
        QCoreApplication::applicationDirPath() + QStringLiteral("/scripts/qqcom-plus-updater.ps1")};
    for (const QString &path : candidates) {
        if (QFileInfo::exists(path)) return QDir::toNativeSeparators(path);
    }
    return {};
}

QString UpdateService::formatSize(qint64 size) const
{
    if (size < 1024 * 1024) return tr("%1 KB").arg(size / 1024.0, 0, 'f', 1);
    return tr("%1 MB").arg(size / (1024.0 * 1024.0), 0, 'f', 1);
}
