#ifndef UPDATESERVICE_H
#define UPDATESERVICE_H

#include "updatemanifest.h"
#include "updateroute.h"

#include <QElapsedTimer>
#include <QObject>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;
class QProgressDialog;
class QSaveFile;
class QTimer;

class UpdateService final : public QObject
{
    Q_OBJECT

public:
    enum class CheckMode { Automatic, Manual };

    explicit UpdateService(QString currentVersion, QObject *parent = nullptr);

    void checkForUpdates(const UpdateSources &sources, CheckMode mode = CheckMode::Automatic);
    // 用镜像取一次清单：能取到合法清单才算可用。新的测速会取消上一次未完成的。
    void probeMirror(const QString &prefix);
    // 本次（或最近一次）检查的清单是否经镜像取得。
    bool lastManifestViaMirror() const { return m_manifestViaMirror; }
    // 本地自测用：发现新版本时不再询问，直接下载。正式启动不调用。
    void setAcceptUpdatesWithoutPrompt(bool accept);

signals:
    // 不打断当前操作的提示。空文本表示清掉状态栏上的“正在检查”。
    void advisory(const QString &text, int milliseconds);
    // 检查阶段结束时恰好发一次：已是最新版本 / 发现新版本 <版本> / 检查更新失败。
    void checkCompleted(const QString &summary);
    // ok 时 message 为空；失败为 地址无效 / 连接失败 / 返回的不是更新信息 之一。
    void mirrorProbed(const QString &prefix, bool ok, int elapsedMs, const QString &message);

private:
    // statusText 是请求发出时显示在状态栏的文字。
    void requestManifest(const QUrl &url, const QString &statusText);
    // 自动线路直连失败后改用镜像清单。已用过或没有回退清单时返回 false。
    bool tryManifestFallback();
    void failCheck();
    void handleManifest(QNetworkReply *reply);
    void finishProbe(QNetworkReply *reply);
    void startDownload(const UpdateOffer &offer);
    void beginDownloadAttempt();
    void scheduleDownloadRetry(const QString &reason);
    void closeDownloadProgress();
    void updateDownloadProgress(qint64 received, qint64 total);
    void finishDownload(QNetworkReply *reply);
    void discardDownload();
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

    QNetworkAccessManager *m_network;
    QNetworkReply *m_reply = nullptr;
    QNetworkReply *m_probeReply = nullptr;
    QString m_probePrefix;
    QElapsedTimer m_probeClock;
    UpdateSources m_sources;
    QString m_lastPackagePrefix; // 上一次下载尝试用的前缀，用来判断是否换了线路
    QTimer *m_stallTimer = nullptr;
    QTimer *m_watchTimer = nullptr;
    QTimer *m_retryTimer = nullptr;
    UpdateOffer m_offer;
    QString m_currentVersion;
    CheckMode m_mode = CheckMode::Automatic;
    QProgressDialog *m_progress = nullptr;
    QSaveFile *m_downloadFile = nullptr;
    QString m_downloadPath;
    qint64 m_expectedSize = 0;
    QByteArray m_expectedSha256;
    qint64 m_bytesReceived = 0;
    qint64 m_bytesTotal = 0;
    qint64 m_nextProgressLog = 0;
    qint64 m_lastByteMs = 0;
    int m_downloadAttempt = 0;
    bool m_manifestViaMirror = false;
    bool m_fallbackUsed = false;
    bool m_busy = false;
    bool m_downloadWriteFailed = false;
    bool m_stallAborted = false;
    bool m_userCanceledDownload = false;
    bool m_acceptWithoutPrompt = false;
};

#endif // UPDATESERVICE_H
