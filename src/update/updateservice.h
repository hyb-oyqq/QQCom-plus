#ifndef UPDATESERVICE_H
#define UPDATESERVICE_H

#include "updatemanifest.h"
#include "updateroute.h"

#include <QElapsedTimer>
#include <QFile>
#include <QNetworkProxy>
#include <QObject>
#include <QUrl>

#include <functional>

class PackageDownload;
class QNetworkAccessManager;
class QNetworkReply;
class QProgressDialog;
class QTimer;

// 一条流程开始时，按这次的代理设置配好它用的 manager，并记一行代理方式（使用系统代理不记，
// 每次查询系统代理另有一行）。使用系统代理装上查询系统代理的工厂；不使用代理是明确的
// NoProxy，不留在 Qt 的默认代理上；自定义代理是明确的 HTTP 或 SOCKS5 代理。
// *current 是 manager 现在的配置，与 wanted 相同（只比较起作用的部分）时不动 manager，换了就更新它。
// 调用方保证 manager 上没有未完成的请求。自定义代理没填地址或端口时不动 manager、返回 false，
// 调用方按失败处理，绝不改为直连。
bool configureUpdateProxy(QNetworkAccessManager *manager, UpdateProxy *current, const UpdateProxy &wanted);

// 安装包连接用的代理，总是明确的决定（不会是 DefaultProxy）。不使用代理是 NoProxy；自定义代理是明确的
// HTTP 或 SOCKS5 代理，连不上就失败，不改为直连；使用系统代理按 url 查一次、取第一项：HttpCachingProxy
// 换成同一地址（含用户名和密码）的 HttpProxy，没有结果或第一项是 DefaultProxy、NoProxy 时直连。
// systemLookup 为空时用 QNetworkProxyFactory::systemProxyForQuery。
// 使用系统代理时记一行 "proxy <地址> -> <摘要>"，格式与清单请求的那一行相同。
QNetworkProxy socketProxyFor(const UpdateProxy &proxy, const QUrl &url,
                             const std::function<QList<QNetworkProxy>(const QNetworkProxyQuery &)> &systemLookup = {});

class UpdateService final : public QObject
{
    Q_OBJECT

public:
    enum class CheckMode { Automatic, Manual };

    explicit UpdateService(QString currentVersion, QObject *parent = nullptr);
    // 下载进行中被销毁（程序退出）时删掉 .part。
    ~UpdateService() override;

    // proxy 用于这次检查的全部请求：清单（含回退镜像）、下载前测速和随后的安装包下载。
    // 调用方必须明确给出代理（没有默认值，忘了传不会悄悄走系统代理）。
    // 自定义代理没填地址或端口时不发任何请求，按检查失败处理。
    void checkForUpdates(const UpdateSources &sources, CheckMode mode, const UpdateProxy &proxy);
    // 用镜像取一次清单：能取到合法清单才算可用。新的测速会取消上一次未完成的。总是使用系统代理。
    void probeMirror(const QString &prefix);
    // 并发测速：对每个前缀（空串表示 GitHub 直连）各取一次原始清单，单项超时 timeoutMs，
    // 全部经 proxy，调用方必须明确给出。
    // 每项恰好发一次 sourceProbed，全部结束后发一次 sourceProbesFinished。
    // 新的一轮会取消上一轮未完成的请求，被取消的不再发信号。
    // 无效前缀和没填全的自定义代理在 probeSources 内部同步上报（甚至 sourceProbesFinished
    // 也可能在返回前发出），调用方必须先设好自己的忙碌状态再调用。
    // 这一路只服务调用方自己：下载前测速是服务内部的独立一轮，两边互不取消、互不串信号。
    void probeSources(const QStringList &prefixes, int timeoutMs, const UpdateProxy &proxy);
    // 直连那一项测速取的地址，默认是 GitHub 原始清单。本地自测用，让直连指向回环源。
    void setDirectProbeUrl(const QUrl &url);
    // 本次（或最近一次）检查的清单是否经镜像取得。
    bool lastManifestViaMirror() const { return m_manifestViaMirror; }
    // 本地自测用：发现新版本时不再询问，直接下载。正式启动不调用。
    void setAcceptUpdatesWithoutPrompt(bool accept);
    // 2.1.0 及更早的包把更新记录叫「固件更新记录.md」，之后改叫「更新记录.md」。升级由旧版本目录里的
    // 更新器执行，它只覆盖、不删除，升级后两份并存。程序启动时调一次：directory 里已有新名字那份、
    // 旧名字那份的开头又是本程序更新记录的标题（# QQCom-plus-…）时，删掉旧的并记一行日志，返回是否删了。
    // 只有旧名字那份、它是个目录，或内容是别的东西时不动。
    static bool removeLegacyNotes(const QString &directory);
    // 仅测试用：安装包下载的卡住时长，和第 2、3、4 次尝试之前各等多久（不够三项时后面沿用最后一项）。
    // 正式启动不调用，默认 10 秒和 400、3000、8000 ms。清单请求的超时不受影响。
    void setDownloadTimingsForTest(int stallMs, const QList<int> &retryPausesMs);

signals:
    // 不打断当前操作的提示。空文本表示清掉状态栏上的“正在检查”。
    void advisory(const QString &text, int milliseconds);
    // 检查阶段结束时恰好发一次：已是最新版本 / 发现新版本 <版本> / 检查更新失败。
    void checkCompleted(const QString &summary);
    // ok 时 message 为空；失败为 地址无效 / 连接失败 / 返回的不是更新信息 之一。
    void mirrorProbed(const QString &prefix, bool ok, int elapsedMs, const QString &message);
    // ok 时 message 为空；失败为 地址无效 / 连接失败 / 连接超时 / 返回的不是更新信息 之一。
    void sourceProbed(const QString &prefix, bool ok, int elapsedMs, const QString &message);
    void sourceProbesFinished();

private:
    // statusText 是请求发出时显示在状态栏的文字。
    void requestManifest(const QUrl &url, const QString &statusText);
    // 自动线路直连失败后改用镜像清单。已用过或没有回退清单时返回 false。
    bool tryManifestFallback();
    void failCheck();
    void handleManifest(QNetworkReply *reply);
    void finishProbe(QNetworkReply *reply);
    // 一轮测速的状态。对外的 probeSources 和下载前测速各用一份，实现共用、互不干扰。
    struct SourceProbeRound {
        QNetworkAccessManager *network = nullptr; // 这一轮的请求经它发出
        QList<QNetworkReply *> replies;
        int left = 0;
        int id = 0;
    };
    void startSourceProbes(SourceProbeRound &round, const QStringList &prefixes, int timeoutMs);
    void cancelSourceProbes(SourceProbeRound &round);
    void finishSourceProbe(SourceProbeRound &round, QNetworkReply *reply, const QString &prefix,
                           qint64 elapsedMs);
    // 一项结果出来 / 一轮收齐：对外那一轮发信号，下载那一轮只记结果并继续下载。
    void reportSourceProbe(SourceProbeRound &round, const QString &prefix, bool ok, int elapsedMs,
                           const QString &message);
    void completeSourceProbes(SourceProbeRound &round);
    // 下载前测速（仅自动线路）：收齐结果后定好 4 次尝试的前缀顺序，再开始第 1 次下载。
    void beginDownloadProbe();
    void finishDownloadProbe();
    void startDownload(const UpdateOffer &offer);
    void beginDownloadAttempt();
    void scheduleDownloadRetry(const QString &reason);
    void closeDownloadProgress();
    void updateDownloadProgress(qint64 received, qint64 total);
    // 一次下载尝试结束（download 是这次尝试的对象，已经安排删除）。
    void finishDownload(PackageDownload *download, bool ok, const QString &error);
    // 这一次的正文正常结束（或 .part 已有清单大小）：改名为安装包，校验大小和 SHA-256，通过就启动更新器。
    void completeDownload();
    // 下载就此放弃：先删掉已下的内容，再记日志（fileProblem 不为空时先记 "package file <fileProblem>"），
    // 然后记 "download failed after <n> attempts (<reason>)"，最后提示 message。
    void giveUpDownload(const QString &reason, const QString &message, const QString &fileProblem = {});
    // 安装包文件出错（problem 形如 "write failed: <错误>"）：按 write failed 放弃，提示无法保存。
    void failOnPackageFile(const QString &problem);
    // 关掉 .part（Windows 上打开着的文件删不掉、也改不了名），删掉 .part 和安装包。
    void discardDownload();
    QString partPath() const;
    // 打开 .part 准备写：append 时接在已有内容后面，否则清空。
    bool openPartFile(bool append);
    void noteDownloadBytes(qint64 received, qint64 total);
    void logDownloadWatch();
    void stopDownloadWatch();
    void armStallTimer(int milliseconds);
    void stopStallTimer();
    void abortStalledTransfer();
    // quietOnAutomatic：启动检查遇到网络或清单问题时只走状态栏，不弹窗。
    void fail(const QString &message, bool quietOnAutomatic = false);
    QString updaterScriptPath() const;
    QString formatSize(qint64 size) const;

    // Qt 不保证在 get() 返回前就定好代理（跟随重定向时还会再查一次），manager 上还有未完成的
    // 请求时不能换代理，所以按流程分开：m_network 服务检查流程（清单、回退、下载前测速），
    // 只在检查开始时（忙碌标记保证没有在途请求）按这次的代理配置；m_probeNetwork 只服务
    // probeSources，在取消上一轮之后配置；probeMirror 用自己的一个，固定使用系统代理。
    // 各自记下当前配置，没变就不动。安装包不经 manager，由 PackageDownload 下载，
    // 代理按 m_networkProxy 经 socketProxyFor 决定。
    QNetworkAccessManager *m_network;
    QNetworkAccessManager *m_probeNetwork;
    QNetworkAccessManager *m_mirrorProbeNetwork = nullptr; // 第一次 probeMirror 时创建
    UpdateProxy m_networkProxy; // 这次检查的代理设置（只留起作用的部分）
    UpdateProxy m_probeNetworkProxy;
    QNetworkReply *m_reply = nullptr;      // 在途的清单请求
    PackageDownload *m_download = nullptr; // 在途的安装包下载，每次尝试一个，结束时 deleteLater
    QNetworkReply *m_probeReply = nullptr;
    QString m_probePrefix;
    QElapsedTimer m_probeClock;
    SourceProbeRound m_publicProbes;   // probeSources
    SourceProbeRound m_downloadProbes; // 下载前测速
    QUrl m_directProbeUrl;
    int m_downloadProbeDirectMs = -1;
    int m_downloadProbeMirrorMs = -1;
    QStringList m_downloadPrefixes; // 下载前测速后的前缀顺序；为空表示按 packagePrefixForAttempt
    UpdateSources m_sources;
    QString m_lastPackagePrefix; // 上一次下载尝试用的前缀，用来判断是否换了线路
    QTimer *m_stallTimer = nullptr;
    QTimer *m_watchTimer = nullptr;
    QTimer *m_retryTimer = nullptr;
    int m_downloadStallMs;      // 安装包下载连续这么久没有新正文就算卡住
    QList<int> m_retryPausesMs; // 第 2、3、4 次尝试之前各等多久
    UpdateOffer m_offer;
    QString m_currentVersion;
    CheckMode m_mode = CheckMode::Automatic;
    QProgressDialog *m_progress = nullptr;
    // <安装包路径>.part：同一次下载的各次尝试共用，尝试进行中打开，收全后改名为安装包。
    QFile m_partFile;
    QString m_downloadPath;
    qint64 m_expectedSize = 0;
    QByteArray m_expectedSha256;
    qint64 m_resumeFrom = 0;        // 这次尝试的 Range 起点（.part 已有的字节数），0 表示没带 Range
    bool m_resumeMismatch = false;  // 206 的总长不是清单大小，这一次被中断
    bool m_resumeWrongLength = false; // 带 Range 的请求收到长度不是清单大小的 200，这一次被中断，.part 留着
    qint64 m_bytesReceived = 0;     // 整个文件的累计字节数（.part 里已有的加上这次收到的）
    qint64 m_bytesTotal = 0;
    qint64 m_nextProgressLog = 0;
    qint64 m_lastByteMs = 0;
    int m_downloadAttempt = 0;
    bool m_manifestViaMirror = false;
    bool m_fallbackUsed = false;
    bool m_busy = false;
    bool m_probingForDownload = false;
    QString m_fileFailure; // 这一次尝试里 .part 出的错（"open failed: …" / "write failed: …"），空表示没有
    bool m_downloadOversize = false; // 正文超过清单大小，这一次被中断
    bool m_stallAborted = false;
    bool m_userCanceledDownload = false;
    bool m_acceptWithoutPrompt = false;
};

#endif // UPDATESERVICE_H
