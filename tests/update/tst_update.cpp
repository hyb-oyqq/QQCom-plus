#include "packagedownload.h"
#include "updatemanifest.h"
#include "updateroute.h"
#include "updateservice.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QtEndian>
#include <QtTest>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h> // 只为一个用例用 LockFileEx 让写盘失败
#endif

#include <algorithm>
#include <memory>
#include <utility>

// QCOMPARE 比较代理设置失败时打出四个字段。放在全局命名空间，QTest 经实参查找才找得到。
char *toString(const UpdateProxy &proxy)
{
    return QTest::toString(QStringLiteral("mode %1 type %2 host \"%3\" port %4")
                               .arg(int(proxy.mode))
                               .arg(int(proxy.type))
                               .arg(proxy.host)
                               .arg(proxy.port));
}

namespace {

QJsonObject downloadObject(const QJsonObject &overrides = {})
{
    QJsonObject download{{QStringLiteral("type"), QStringLiteral("zip")},
                         {QStringLiteral("url"),
                          QStringLiteral("https://github.com/hyb-oyqq/QQCom-plus/releases/download/v0.2.0/"
                                         "QQCom-plus-0.2.0-win64.zip")},
                         {QStringLiteral("size"), 128},
                         {QStringLiteral("sha256"), QString(64, QLatin1Char('a'))}};
    for (auto it = overrides.constBegin(); it != overrides.constEnd(); ++it)
        download.insert(it.key(), it.value());
    return download;
}

QByteArray manifestJson(const QJsonObject &overrides = {})
{
    QJsonObject root{{QStringLiteral("schema"), 1},
                     {QStringLiteral("product"), QStringLiteral("QQCom-plus")},
                     {QStringLiteral("channel"), QStringLiteral("stable")},
                     {QStringLiteral("version"), QStringLiteral("0.2.0")},
                     {QStringLiteral("mandatory"), false},
                     {QStringLiteral("download"), downloadObject()},
                     {QStringLiteral("notesUrl"),
                      QStringLiteral("https://github.com/hyb-oyqq/QQCom-plus/releases/tag/v0.2.0")}};
    for (auto it = overrides.constBegin(); it != overrides.constEnd(); ++it)
        root.insert(it.key(), it.value());
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

ManifestStatus evaluate(const QByteArray &json, const QString &current, UpdateOffer *offer = nullptr,
                        QString *reason = nullptr)
{
    return evaluateUpdateManifest(json, current, offer, reason);
}

// 下载用的时间参数（经 UpdateService::setDownloadTimingsForTest）。大多数用例只需要「卡住发生了」或「4 次都失败了」，
// 用短的卡住时长和重试间隔跑得快。卡住时长取 3 秒：等卡住真的发生的用例，以及收正文时不该卡住的用例，
// 都要求两段正文之间事件循环停顿不超过它，1 秒在很忙的机器上余量不够；只有故意卡住的几行要多等这点时间。
// 要在重试间隔里动手的用例把那一段放长到 ActingPauseMs，不和短间隔赛跑；
// 要趁连接停着（发了一部分就不再发，或一直不应答）动手的用例把卡住时长放长到 ActingStallMs，不和卡住计时赛跑。
// 产品默认值（10 秒、400/3000/8000 ms）由 stalledDownloadLogsStall 和 defaultRetryPauses 按真实时间固定住。
constexpr int FastStallMs = 3000;
constexpr int FastPauseMs = 30;
constexpr int ActingPauseMs = 2000;
constexpr int ActingStallMs = 5000;

QList<int> fastPausesMs()
{
    return {FastPauseMs, FastPauseMs, FastPauseMs};
}

// 第 attempt 次（2..4）之前那段间隔放长到 ActingPauseMs，其余仍是短间隔。
QList<int> actingPauseBefore(int attempt)
{
    QList<int> pauses = fastPausesMs();
    pauses[attempt - 2] = ActingPauseMs;
    return pauses;
}

// 仅测试用的本地 HTTP 服务：按请求行里的路径做最长前缀匹配，回一个固定响应后关连接。
class FakeHttpServer final : public QObject
{
public:
    FakeHttpServer()
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) serve(socket);
        });
        m_listening = m_server.listen(QHostAddress::LocalHost, 0);
    }

    bool isListening() const { return m_listening; }
    quint16 port() const { return m_server.serverPort(); }
    QString origin() const { return QStringLiteral("http://127.0.0.1:%1/").arg(m_server.serverPort()); }
    // delayMs 毫秒后才应答；小于 0 表示永不应答。
    void route(const QString &pathPrefix, int status, const QByteArray &body, int delayMs = 0)
    {
        m_routes.insert(pathPrefix, {status, body, delayMs});
    }
    // 收到请求后连接保持打开、不应答，用来模拟不通的源。
    void routeHang(const QString &pathPrefix) { route(pathPrefix, 200, {}, -1); }
    // 声明 declaredLength 字节但只发 body，随后保持连接，用来模拟下载中途卡住。
    void routeStall(const QString &pathPrefix, qint64 declaredLength, const QByteArray &body)
    {
        m_routes.insert(pathPrefix, {200, body, 0, declaredLength, true});
    }
    // 不发 Content-Length，发完 body 后保持连接：正文本该收到断开为止，对方却一直不断开。
    void routeWithoutLength(const QString &pathPrefix, const QByteArray &body)
    {
        Response response{200, body, 0, -1, true};
        response.withLength = false;
        m_routes.insert(pathPrefix, response);
    }
    // 302 跳到 location。
    void routeRedirect(const QString &pathPrefix, const QByteArray &location)
    {
        Response response{302, {}, 0};
        response.extraHeaders = "Location: " + location + "\r\n";
        m_routes.insert(pathPrefix, response);
    }

    // 带 Range（bytes=N-）的请求怎么应答。不带 Range 的请求总是 200 全文。
    enum class Resume {
        Honor,         // 206，Content-Range: bytes N-(大小-1)/大小
        Ignore,        // 不理 Range，200 全文
        WrongStart,    // 206，但范围从 N+1 开始
        WrongTotal,    // 206，范围从 N 开始，但总长比文件多 1000
        Unsatisfiable, // 416
    };
    struct FileStep {
        Resume resume = Resume::Honor;
        qint64 cut = -1;          // 正文只发这么多字节（声明的长度不变）；< 0 全发
        bool withLength = true;   // 带 Content-Length
        bool chunked = false;     // 用分块传输（不带 Content-Length），按 cut 截短后照常以空块结尾
        bool holdOpen = false;    // 发完不断开
        bool silent = false;      // 收下请求，一直不应答
        qint64 extraLength = 0;   // 200 时声明的长度比实际多这么多
        QByteArray content;       // 非空时这一次发它（大小与 file 相同），不发 file
        QByteArray redirect;      // 非空时回 302 跳到这里
    };
    // 安装包路由：第 i 次请求按 steps 的第 i 项应答，用完后一直用最后一项。
    void routeFile(const QString &pathPrefix, const QByteArray &file, const QList<FileStep> &steps)
    {
        m_files.insert(pathPrefix, {file, steps, 0});
    }

    QStringList requestedPaths() const { return m_paths; }
    QList<QByteArray> requestLines() const { return m_lines; }
    // 路径以 prefix 开头的请求各自带的 Range 值（如 "bytes=100-"），没带时是空串。
    QList<QByteArray> rangesFor(const QString &prefix) const
    {
        QList<QByteArray> ranges;
        for (qsizetype i = 0; i < m_paths.size(); ++i) {
            if (m_paths.at(i).startsWith(prefix)) ranges << m_ranges.at(i);
        }
        return ranges;
    }
    void clearRequests()
    {
        m_paths.clear();
        m_lines.clear();
        m_ranges.clear();
    }

private:
    struct FileRoute {
        QByteArray file;
        QList<FileStep> steps;
        int served = 0;
    };

    static void serveFile(QTcpSocket *socket, FileRoute &route, const QByteArray &range)
    {
        const FileStep step = route.steps.at(qMin(route.served, int(route.steps.size()) - 1));
        ++route.served;
        if (step.silent) return;
        if (!step.redirect.isEmpty()) {
            socket->write("HTTP/1.1 302 Found\r\nLocation: " + step.redirect
                          + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            socket->disconnectFromHost();
            return;
        }
        const QByteArray file = step.content.isEmpty() ? route.file : step.content;
        const qint64 size = file.size();
        qint64 from = -1;
        if (range.startsWith("bytes=") && range.endsWith('-')) from = range.mid(6).chopped(1).toLongLong();
        QByteArray status = "200 OK";
        QByteArray fields;
        QByteArray body;
        qint64 length = 0; // Content-Length 的值
        if (from < 0 || step.resume == Resume::Ignore) {
            body = file;
            length = size + step.extraLength;
        } else if (step.resume == Resume::Unsatisfiable) {
            status = "416 Range Not Satisfiable";
            fields = "Content-Range: bytes */" + QByteArray::number(size) + "\r\n";
        } else {
            const qint64 start = step.resume == Resume::WrongStart ? from + 1 : from;
            const qint64 total = step.resume == Resume::WrongTotal ? size + 1000 : size;
            body = step.resume == Resume::WrongTotal ? QByteArray(total - start, 'z') : file.mid(start);
            status = "206 Partial Content";
            fields = "Content-Range: bytes " + QByteArray::number(start) + '-' + QByteArray::number(total - 1) + '/'
                   + QByteArray::number(total) + "\r\n";
            length = body.size();
        }
        if (step.cut >= 0) body.truncate(step.cut);
        if (step.chunked) {
            fields += "Transfer-Encoding: chunked\r\n";
            QByteArray chunks;
            for (qsizetype pos = 0; pos < body.size(); pos += 16384) {
                const QByteArray piece = body.mid(pos, 16384);
                chunks += QByteArray::number(piece.size(), 16) + "\r\n" + piece + "\r\n";
            }
            body = chunks + "0\r\n\r\n";
        } else if (step.withLength) {
            fields += "Content-Length: " + QByteArray::number(length) + "\r\n";
        }
        socket->write("HTTP/1.1 " + status + "\r\n" + fields + "Connection: close\r\n\r\n" + body);
        if (!step.holdOpen) socket->disconnectFromHost();
    }

    struct Response {
        int status;
        QByteArray body;
        int delayMs;
        qint64 declaredLength = -1;
        bool holdOpen = false;
        bool withLength = true;
        QByteArray extraHeaders;
    };

    void serve(QTcpSocket *socket)
    {
        connect(socket, &QTcpSocket::readyRead, socket, [this, socket] {
            const QByteArray data = socket->property("request").toByteArray() + socket->readAll();
            socket->setProperty("request", data);
            if (!data.contains("\r\n\r\n") || socket->property("served").toBool()) return;
            socket->setProperty("served", true);
            const QByteArray requestLine = data.left(data.indexOf("\r\n"));
            const QList<QByteArray> parts = requestLine.split(' ');
            const QString path = parts.size() >= 2 ? QString::fromLatin1(parts.at(1)) : QString();
            QByteArray range;
            for (const QByteArray &line : data.left(data.indexOf("\r\n\r\n")).split('\n')) {
                const QByteArray field = line.trimmed();
                if (field.toLower().startsWith("range:")) range = field.mid(6).trimmed();
            }
            m_paths << path;
            m_lines << requestLine;
            m_ranges << range;
            FileRoute *file = nullptr;
            qsizetype fileMatch = -1;
            for (auto it = m_files.begin(); it != m_files.end(); ++it) {
                if (path.startsWith(it.key()) && it.key().size() > fileMatch) {
                    fileMatch = it.key().size();
                    file = &it.value();
                }
            }
            if (file) {
                serveFile(socket, *file, range);
                return;
            }
            Response response{404, {}, 0};
            int bestLength = -1;
            for (auto it = m_routes.constBegin(); it != m_routes.constEnd(); ++it) {
                if (path.startsWith(it.key()) && it.key().size() > bestLength) {
                    bestLength = it.key().size();
                    response = it.value();
                }
            }
            const qint64 length = response.declaredLength >= 0 ? response.declaredLength : response.body.size();
            QByteArray reply = "HTTP/1.1 " + QByteArray::number(response.status) + " X\r\n";
            if (response.withLength) reply += "Content-Length: " + QByteArray::number(length) + "\r\n";
            reply += response.extraHeaders + "Connection: close\r\n\r\n" + response.body;
            if (response.delayMs < 0) return;
            const bool holdOpen = response.holdOpen;
            const auto send = [socket, reply, holdOpen] {
                socket->write(reply);
                if (!holdOpen) socket->disconnectFromHost();
            };
            if (response.delayMs == 0) {
                send();
                return;
            }
            // 以 socket 为上下文：客户端提前断开时 socket 被删除，定时器随之取消。
            QTimer::singleShot(response.delayMs, socket, send);
        });
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    }

    QTcpServer m_server;
    bool m_listening = false;
    QHash<QString, Response> m_routes;
    QHash<QString, FileRoute> m_files;
    QStringList m_paths;
    QList<QByteArray> m_lines;
    QList<QByteArray> m_ranges;
};

bool adviceContains(const QSignalSpy &advisory, const QString &text)
{
    for (const QList<QVariant> &args : advisory) {
        if (args.value(0).toString() == text) return true;
    }
    return false;
}

int countPathsStartingWith(const QStringList &paths, const QString &prefix)
{
    int count = 0;
    for (const QString &path : paths) {
        if (path.startsWith(prefix)) ++count;
    }
    return count;
}

} // namespace

class UpdateManifestTest final : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void acceptsNewerStableRelease();
    void acceptsBetaChannelAndUppercaseHash();
    void ignoresSameVersionAndDowngrade();
    void rejectsProtocolAndPackageFields_data();
    void rejectsProtocolAndPackageFields();
    void packageFileMatchesChecksSizeAndHash();
    void removesLegacyNotesOnlyBesideNewOnes();
    void unwrapsContentsApiPayload();
    void loopbackOriginDoesNotWidenProductionUrls();
    void resolvesAutoLineWithMirrorFallback();
    void resolvesMirrorAndDirectLines();
    void unusableMirrorFallsBackToDirect();
    void normalizesMirrorPrefix_data();
    void normalizesMirrorPrefix();
    void loopbackMirrorPrefixOnlyWhenOriginActive();
    void appliesMirrorToReleaseUrl();
    void packagePrefixFollowsManifestRoute();
    void updateLineKeysRoundTrip();
    void builtinMirrorsAreNormalized();
    void mirrorDisplayNameIsHost();
    void updatePromptDetailsDisclosesMirrorAndNotes();
    void autoLineRetriesManifestThroughMirror();
    void directSuccessDoesNotTouchMirror();
    void autoLineGivesUpAfterMirrorFails();
    void mirrorProbeReportsAvailability();
    void mirrorProbeRejectsNonManifestBody();
    void autoDownloadOrderRules();
    void probeSourcesReportsEach();
    void autoDownloadProbesThenStarts_data();
    void autoDownloadProbesThenStarts();
    void nonAutoLinesSkipProbe();
    void cancelDuringProbeStartsNothing();
    void settingsProbeSurvivesDownloadProbe();
    void downloadProbeSurvivesSettingsProbe();
    void stalledDownloadLogsStall();
    void updateLogRecordsAcceptanceAndHash();
    void updateLogTimestampsCarryOffset();
    void proxySettingsRoundTrip();
    void proxyHostMustBeBareHost();
    void loopbackSelfTestIgnoresProxy();
    void customProxyIsMandatory();
    void noProxyIgnoresSystemProxy();
    void proxyModesConfigureNetworkManager();
    void socketProxyForMapsModes();
    void packageDownloadFetchesBody();
    void bodyFramingVariants();
    void prematureCloseIsAnError();
    void redirectsAreFollowedSafely();
    void statusAndHeaderErrors();
    void abortStopsEverything();
    void packageDownloadWorksThroughProxies();
    void proxyDecisionIsRequired();
    void partialResponseMustMatchRequest();
    void requestTargetIsEncoded();
    void packageRedirectMustStayAllowed();
    void oversizedPackageBodyIsAborted();
    void stallBeforeResponseLogsStall();
    void interruptedDownloadResumesFromOffset();
    void resumeFallsBackToFullDownload();
    void mismatchAfterResumeRestartsFromZero();
    void downloadFailureIsLogged();
    void partialFileNeverOutlivesTheDownload();
    void shortBodyIsAMismatch();
    void fileErrorsEndTheDownload();
    void wrongPageOnResumeKeepsPartialFile();
    void completePartIsVerifiedOnLastAttempt();
    void retryPausesGrow();
    void defaultRetryPauses();
    void downloadTimingsAreClamped();

private:
    QTemporaryDir m_logDir;
};

void UpdateManifestTest::initTestCase()
{
    // 更新日志写到临时目录，不污染 %TEMP%\QQCom-plus-update。
    QVERIFY(m_logDir.isValid());
    qputenv("QQCOM_UPDATE_LOG", m_logDir.filePath(QStringLiteral("update.log")).toUtf8());
    // 进程里第一次显示进度框要加载样式、字体等，冷启动时实测一秒多，这段时间事件循环停着；更新服务在显示进度框之前
    // 已经开始卡住计时。先在这里显示并画一次，免得哪个用例的短卡住时长（FastStallMs）被它拖过。offscreen 下不上桌面。
    QProgressDialog warmUp(QStringLiteral("正在下载更新"), QStringLiteral("取消"), 0, 100);
    warmUp.setMinimumDuration(0);
    warmUp.show();
    QVERIFY(QTest::qWaitForWindowExposed(&warmUp));
    warmUp.grab();
    warmUp.close();
}

void UpdateManifestTest::acceptsNewerStableRelease()
{
    UpdateOffer offer;
    QString reason = QStringLiteral("unchanged");
    QCOMPARE(evaluate(manifestJson(), QStringLiteral("0.1.0"), &offer, &reason),
             ManifestStatus::UpdateAvailable);
    QVERIFY(reason.isEmpty());
    QCOMPARE(offer.version, QStringLiteral("0.2.0"));
    QCOMPARE(offer.channel, QStringLiteral("stable"));
    QCOMPARE(offer.packageUrl.toString(),
             QStringLiteral("https://github.com/hyb-oyqq/QQCom-plus/releases/download/v0.2.0/"
                            "QQCom-plus-0.2.0-win64.zip"));
    QCOMPARE(offer.size, 128);
    QCOMPARE(offer.sha256.size(), 32);
    QCOMPARE(offer.notesUrl, QStringLiteral("https://github.com/hyb-oyqq/QQCom-plus/releases/tag/v0.2.0"));
    QVERIFY(!offer.mandatory);

    QJsonObject newer{{QStringLiteral("version"), QStringLiteral("0.1.10")}};
    QCOMPARE(evaluate(manifestJson(newer), QStringLiteral("0.1.9")), ManifestStatus::UpdateAvailable);
}

void UpdateManifestTest::acceptsBetaChannelAndUppercaseHash()
{
    UpdateOffer offer;
    const QString hash(64, QLatin1Char('B'));
    QJsonObject overrides{{QStringLiteral("channel"), QStringLiteral("beta")},
                          {QStringLiteral("mandatory"), true},
                          {QStringLiteral("download"), downloadObject({{QStringLiteral("sha256"), hash}})}};
    QCOMPARE(evaluate(manifestJson(overrides), QStringLiteral("0.1.0"), &offer),
             ManifestStatus::UpdateAvailable);
    QCOMPARE(offer.channel, QStringLiteral("beta"));
    QVERIFY(offer.mandatory);
    QCOMPARE(offer.sha256, QByteArray::fromHex(hash.toLatin1()));
}

void UpdateManifestTest::ignoresSameVersionAndDowngrade()
{
    QCOMPARE(evaluate(manifestJson(), QStringLiteral("0.2.0")), ManifestStatus::NotNewer);
    QCOMPARE(evaluate(manifestJson(), QStringLiteral("0.2.1")), ManifestStatus::NotNewer);
    QCOMPARE(evaluate(manifestJson({{QStringLiteral("version"), QStringLiteral("0.1.0")}}),
                      QStringLiteral("0.2.0")),
             ManifestStatus::NotNewer);
}

void UpdateManifestTest::rejectsProtocolAndPackageFields_data()
{
    QTest::addColumn<QJsonObject>("overrides");
    QTest::addColumn<QByteArray>("raw");

    QTest::newRow("schema") << QJsonObject{{QStringLiteral("schema"), 2}} << QByteArray();
    QTest::newRow("schema string") << QJsonObject{{QStringLiteral("schema"), QStringLiteral("1")}}
                                   << QByteArray();
    QTest::newRow("product") << QJsonObject{{QStringLiteral("product"), QStringLiteral("qqcom-plus")}}
                             << QByteArray();
    QTest::newRow("original product") << QJsonObject{{QStringLiteral("product"), QStringLiteral("QQCom")}}
                                      << QByteArray();
    QTest::newRow("channel") << QJsonObject{{QStringLiteral("channel"), QStringLiteral("gamma")}}
                             << QByteArray();
    QTest::newRow("version") << QJsonObject{{QStringLiteral("version"), QStringLiteral("0.2")}}
                             << QByteArray();
    QTest::newRow("prerelease")
        << QJsonObject{{QStringLiteral("version"), QStringLiteral("0.2.0-beta")}} << QByteArray();
    QTest::newRow("type") << QJsonObject{{QStringLiteral("download"),
                                          downloadObject({{QStringLiteral("type"), QStringLiteral("exe")}})}}
                          << QByteArray();
    QTest::newRow("http") << QJsonObject{{QStringLiteral("download"),
                                          downloadObject({{QStringLiteral("url"),
                                                           QStringLiteral("http://example.com/QQCom.zip")}})}}
                          << QByteArray();
    QTest::newRow("size") << QJsonObject{{QStringLiteral("download"),
                                          downloadObject({{QStringLiteral("size"), 0}})}}
                          << QByteArray();
    QTest::newRow("fractional size")
        << QJsonObject{{QStringLiteral("download"), downloadObject({{QStringLiteral("size"), 1.5}})}}
        << QByteArray();
    QTest::newRow("sha") << QJsonObject{{QStringLiteral("download"),
                                         downloadObject({{QStringLiteral("sha256"), QStringLiteral("abcd")}})}}
                         << QByteArray();
    QTest::newRow("json") << QJsonObject() << QByteArray("{");
    QTest::newRow("array") << QJsonObject() << QByteArray("[]");
}

void UpdateManifestTest::rejectsProtocolAndPackageFields()
{
    QFETCH(QJsonObject, overrides);
    QFETCH(QByteArray, raw);
    const QByteArray json = raw.isEmpty() ? manifestJson(overrides) : raw;
    QString reason;
    QCOMPARE(evaluate(json, QStringLiteral("0.1.0"), nullptr, &reason), ManifestStatus::Rejected);
    QVERIFY2(!reason.isEmpty(), qPrintable(QString::fromUtf8(json)));
}

void UpdateManifestTest::packageFileMatchesChecksSizeAndHash()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("QQCom-plus-0.2.0-win64.zip"));
    const QByteArray bytes = QByteArrayLiteral("qqcom-ota-package");
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(bytes), qint64(bytes.size()));
    file.close();

    const QByteArray hash = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
    QVERIFY(packageFileMatches(path, bytes.size(), hash));
    QVERIFY(!packageFileMatches(path, bytes.size() + 1, hash));
    QVERIFY(!packageFileMatches(path, bytes.size(), QByteArray(32, '\x11')));
    QVERIFY(!packageFileMatches(path, bytes.size(), QByteArray()));
    QVERIFY(!packageFileMatches(dir.filePath(QStringLiteral("missing.zip")), bytes.size(), hash));
}

void UpdateManifestTest::loopbackOriginDoesNotWidenProductionUrls()
{
    clearLoopbackUpdateOrigin();
    const QUrl package(QStringLiteral("http://127.0.0.1:9/QQCom-plus-0.1.1-win64.zip"));
    QVERIFY(!isAllowedUpdateUrl(package));
    QJsonObject local{{QStringLiteral("download"),
                       downloadObject({{QStringLiteral("url"), package.toString()},
                                       {QStringLiteral("size"), 16}})}};
    QCOMPARE(evaluate(manifestJson(local), QStringLiteral("0.1.0")), ManifestStatus::Rejected);

    setLoopbackUpdateOrigin(QUrl(QStringLiteral("http://127.0.0.1:9/")));
    QVERIFY(loopbackUpdateOriginActive());
    QVERIFY(isAllowedUpdateUrl(package));
    QVERIFY(isAllowedUpdateUrl(QUrl(QStringLiteral("https://github.com/hyb-oyqq/QQCom-plus/releases"))));
    QVERIFY(!isAllowedUpdateUrl(QUrl(QStringLiteral("http://127.0.0.1:10/QQCom.zip"))));
    QVERIFY(!isAllowedUpdateUrl(QUrl(QStringLiteral("http://127.0.0.1:9/QQCom.zip?x=1"))));
    QVERIFY(!isAllowedUpdateUrl(QUrl(QStringLiteral("http://localhost:9/QQCom.zip"))));
    QCOMPARE(evaluate(manifestJson(local), QStringLiteral("0.1.0")), ManifestStatus::UpdateAvailable);

    setLoopbackUpdateOrigin(QUrl(QStringLiteral("http://example.com/")));
    QVERIFY(!loopbackUpdateOriginActive());
    QVERIFY(!isAllowedUpdateUrl(package));
    clearLoopbackUpdateOrigin();
}

void UpdateManifestTest::unwrapsContentsApiPayload()
{
    const QByteArray manifest = manifestJson();
    QString encoded = QString::fromLatin1(manifest.toBase64());
    encoded.insert(8, QLatin1Char('\n'));
    const QJsonObject envelope{{QStringLiteral("type"), QStringLiteral("file")},
                               {QStringLiteral("encoding"), QStringLiteral("base64")},
                               {QStringLiteral("content"), encoded}};
    const QByteArray wrapped = QJsonDocument(envelope).toJson(QJsonDocument::Compact);
    QCOMPARE(unwrapManifestBody(wrapped), manifest);
    QCOMPARE(unwrapManifestBody(manifest), manifest);
}

void UpdateManifestTest::resolvesAutoLineWithMirrorFallback()
{
    const auto s = resolveUpdateSources(UpdateLine::Auto, QStringLiteral("https://ghfast.top"));
    QCOMPARE(s.manifest, QUrl(QString::fromLatin1(DirectManifestUrl)));
    QVERIFY(!s.manifestViaMirror);
    QCOMPARE(s.fallbackManifest,
             QUrl(QStringLiteral("https://ghfast.top/") + QString::fromLatin1(RawManifestUrl)));
    QCOMPARE(s.mirrorPrefix, QStringLiteral("https://ghfast.top/"));
}

void UpdateManifestTest::resolvesMirrorAndDirectLines()
{
    const auto m = resolveUpdateSources(UpdateLine::Mirror, QStringLiteral("https://ghfast.top/"));
    QCOMPARE(m.manifest,
             QUrl(QStringLiteral("https://ghfast.top/") + QString::fromLatin1(RawManifestUrl)));
    QVERIFY(m.manifestViaMirror);
    QVERIFY(m.fallbackManifest.isEmpty());
    QCOMPARE(m.mirrorPrefix, QStringLiteral("https://ghfast.top/"));
    const auto d = resolveUpdateSources(UpdateLine::Direct, QStringLiteral("https://ghfast.top/"));
    QCOMPARE(d.manifest, QUrl(QString::fromLatin1(DirectManifestUrl)));
    QVERIFY(!d.manifestViaMirror);
    QVERIFY(d.fallbackManifest.isEmpty());
    QVERIFY(d.mirrorPrefix.isEmpty());
}

void UpdateManifestTest::unusableMirrorFallsBackToDirect()
{
    // 手改 ini 写坏前缀时，三条线路都退回直连。
    for (const UpdateLine line : {UpdateLine::Auto, UpdateLine::Mirror, UpdateLine::Direct}) {
        for (const QString &bad : {QString(), QStringLiteral("http://ghfast.top/"), QStringLiteral("not a url")}) {
            const auto s = resolveUpdateSources(line, bad);
            QCOMPARE(s.manifest, QUrl(QString::fromLatin1(DirectManifestUrl)));
            QVERIFY(!s.manifestViaMirror);
            QVERIFY(s.fallbackManifest.isEmpty());
            QVERIFY(s.mirrorPrefix.isEmpty());
        }
    }
}

void UpdateManifestTest::normalizesMirrorPrefix_data()
{
    QTest::addColumn<QString>("input");
    QTest::addColumn<QString>("expected");
    QTest::newRow("append slash") << "https://ghfast.top" << "https://ghfast.top/";
    QTest::newRow("trim spaces") << " https://a.example/gh/ " << "https://a.example/gh/";
    QTest::newRow("http") << "http://a.example/" << "";
    QTest::newRow("ftp") << "ftp://a.example/" << "";
    QTest::newRow("userinfo") << "https://u:p@a.example/" << "";
    QTest::newRow("query") << "https://a.example/?x=1" << "";
    QTest::newRow("fragment") << "https://a.example/#f" << "";
    QTest::newRow("empty") << "" << "";
}

void UpdateManifestTest::normalizesMirrorPrefix()
{
    QFETCH(QString, input);
    QFETCH(QString, expected);
    QCOMPARE(normalizeMirrorPrefix(input), expected);
}

void UpdateManifestTest::loopbackMirrorPrefixOnlyWhenOriginActive()
{
    clearLoopbackUpdateOrigin();
    QCOMPARE(normalizeMirrorPrefix(QStringLiteral("http://127.0.0.1:8123/m/")), QString());
    setLoopbackUpdateOrigin(QUrl(QStringLiteral("http://127.0.0.1:8123/")));
    QCOMPARE(normalizeMirrorPrefix(QStringLiteral("http://127.0.0.1:8123/m")),
             QStringLiteral("http://127.0.0.1:8123/m/"));
    QCOMPARE(normalizeMirrorPrefix(QStringLiteral("http://127.0.0.1:9999/m/")), QString());
    clearLoopbackUpdateOrigin();
}

void UpdateManifestTest::appliesMirrorToReleaseUrl()
{
    const QUrl zip(QStringLiteral("https://github.com/hyb-oyqq/QQCom-plus/releases/download/v2.0.0/"
                                  "QQCom-plus-2.0.0-win64.zip"));
    const QUrl mirrored = applyMirror(QStringLiteral("https://ghfast.top/"), zip);
    QCOMPARE(mirrored.toString(), QStringLiteral("https://ghfast.top/") + zip.toString());
    QVERIFY(isAllowedUpdateUrl(mirrored));
    QCOMPARE(applyMirror(QString(), zip), zip);
}

void UpdateManifestTest::packagePrefixFollowsManifestRoute()
{
    const auto autoS = resolveUpdateSources(UpdateLine::Auto, QStringLiteral("https://ghfast.top/"));
    QCOMPARE(packagePrefixForAttempt(autoS, false, 1), QString());
    QCOMPARE(packagePrefixForAttempt(autoS, false, 2), QStringLiteral("https://ghfast.top/"));
    QCOMPARE(packagePrefixForAttempt(autoS, true, 1), QStringLiteral("https://ghfast.top/"));
    const auto direct = resolveUpdateSources(UpdateLine::Direct, QStringLiteral("https://ghfast.top/"));
    QCOMPARE(packagePrefixForAttempt(direct, false, 3), QString());
    // 镜像线路没有回退清单：直连的第 2 次也不换镜像。
    UpdateSources noFallback = UpdateSources::direct(QUrl(QString::fromLatin1(DirectManifestUrl)));
    noFallback.mirrorPrefix = QStringLiteral("https://ghfast.top/");
    QCOMPARE(packagePrefixForAttempt(noFallback, false, 2), QString());
}

void UpdateManifestTest::updateLineKeysRoundTrip()
{
    for (const UpdateLine line : {UpdateLine::Auto, UpdateLine::Mirror, UpdateLine::Direct})
        QCOMPARE(updateLineFromKey(updateLineKey(line)), line);
    QCOMPARE(updateLineKey(UpdateLine::Mirror), QStringLiteral("mirror"));
    QCOMPARE(updateLineKey(UpdateLine::Direct), QStringLiteral("direct"));
    QCOMPARE(updateLineKey(UpdateLine::Auto), QStringLiteral("auto"));
    QCOMPARE(updateLineFromKey(QStringLiteral("garbage")), UpdateLine::Auto);
}

void UpdateManifestTest::builtinMirrorsAreNormalized()
{
    const QList<MirrorPreset> presets = builtinMirrors();
    QVERIFY(!presets.isEmpty());
    for (const MirrorPreset &preset : presets) {
        QVERIFY(!preset.prefix.isEmpty());
        QCOMPARE(normalizeMirrorPrefix(preset.prefix), preset.prefix);
        QCOMPARE(preset.label, mirrorDisplayName(preset.prefix));
    }
}

void UpdateManifestTest::mirrorDisplayNameIsHost()
{
    QCOMPARE(mirrorDisplayName(QStringLiteral("https://ghfast.top/")), QStringLiteral("ghfast.top"));
}

void UpdateManifestTest::updatePromptDetailsDisclosesMirrorAndNotes()
{
    const QString mirror = QStringLiteral("https://ghfast.top/");
    const QString notes = QStringLiteral("https://github.com/hyb-oyqq/QQCom-plus/releases/tag/v0.2.0");
    // 经镜像：先写明来源镜像，再给说明页。
    QCOMPARE(updatePromptDetails(true, mirror, notes),
             QStringLiteral("更新信息来自镜像 ghfast.top\n") + notes);
    QCOMPARE(updatePromptDetails(true, mirror, QString()), QStringLiteral("更新信息来自镜像 ghfast.top"));
    // 直连：没有镜像那一行。
    QCOMPARE(updatePromptDetails(false, QString(), notes), notes);
    QCOMPARE(updatePromptDetails(false, mirror, notes), notes);
    QCOMPARE(updatePromptDetails(false, QString(), QString()), QString());
    // 说明页地址来自可能经镜像转发的清单：不是 HTTPS 地址的一律不显示。
    QCOMPARE(updatePromptDetails(false, QString(), QStringLiteral("http://example.com/notes")), QString());
    QCOMPARE(updatePromptDetails(false, QString(), QStringLiteral("<a href=\"https://x.example/\">点我</a>")),
             QString());
    QCOMPARE(updatePromptDetails(true, mirror, QStringLiteral("javascript:alert(1)")),
             QStringLiteral("更新信息来自镜像 ghfast.top"));
}

void UpdateManifestTest::autoLineRetriesManifestThroughMirror()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    setLoopbackUpdateOrigin(QUrl(server.origin()));
    const QString origin = server.origin();
    const QString p = origin + QStringLiteral("mirror/");
    const QUrl mirrorManifest = applyMirror(p, QUrl(QString::fromLatin1(RawManifestUrl)));
    server.route(QStringLiteral("/direct"), 503, {});
    server.route(QStringLiteral("/mirror/"), 200, manifestJson());

    UpdateService service(QStringLiteral("0.2.0"));
    QSignalSpy done(&service, &UpdateService::checkCompleted);
    QSignalSpy notes(&service, &UpdateService::advisory);
    service.checkForUpdates({QUrl(origin + QStringLiteral("direct/stable.json")), false, mirrorManifest, p},
                            UpdateService::CheckMode::Automatic, UpdateProxy());
    QVERIFY(done.wait(15000));
    QCOMPARE(done.first().first().toString(), QStringLiteral("已是最新版本"));
    QVERIFY(service.lastManifestViaMirror());
    QVERIFY(adviceContains(notes, QStringLiteral("已改用镜像线路")));
    // 状态栏只有一格：镜像提示之后不能再被「正在检查更新」盖掉。
    int mirrorNote = -1;
    int lastChecking = -1;
    for (int i = 0; i < notes.count(); ++i) {
        const QString text = notes.at(i).value(0).toString();
        if (text == QStringLiteral("已改用镜像线路")) mirrorNote = i;
        if (text == QStringLiteral("正在检查更新")) lastChecking = i;
    }
    QVERIFY(mirrorNote > lastChecking);
    clearLoopbackUpdateOrigin();
}

void UpdateManifestTest::directSuccessDoesNotTouchMirror()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    setLoopbackUpdateOrigin(QUrl(server.origin()));
    const QString origin = server.origin();
    const QString p = origin + QStringLiteral("mirror/");
    const QUrl mirrorManifest = applyMirror(p, QUrl(QString::fromLatin1(RawManifestUrl)));
    server.route(QStringLiteral("/direct"), 200, manifestJson());
    server.route(QStringLiteral("/mirror/"), 200, manifestJson());

    UpdateService service(QStringLiteral("0.2.0"));
    QSignalSpy done(&service, &UpdateService::checkCompleted);
    service.checkForUpdates({QUrl(origin + QStringLiteral("direct/stable.json")), false, mirrorManifest, p},
                            UpdateService::CheckMode::Automatic, UpdateProxy());
    QVERIFY(done.wait(15000));
    QCOMPARE(done.first().first().toString(), QStringLiteral("已是最新版本"));
    QCOMPARE(countPathsStartingWith(server.requestedPaths(), QStringLiteral("/mirror/")), 0);
    QVERIFY(!service.lastManifestViaMirror());
    clearLoopbackUpdateOrigin();
}

void UpdateManifestTest::autoLineGivesUpAfterMirrorFails()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    setLoopbackUpdateOrigin(QUrl(server.origin()));
    const QString origin = server.origin();
    const QString p = origin + QStringLiteral("mirror/");
    const QUrl mirrorManifest = applyMirror(p, QUrl(QString::fromLatin1(RawManifestUrl)));
    server.route(QStringLiteral("/direct"), 503, {});
    server.route(QStringLiteral("/mirror/"), 200, QByteArrayLiteral("<html>blocked</html>"));

    UpdateService service(QStringLiteral("0.2.0"));
    QSignalSpy done(&service, &UpdateService::checkCompleted);
    service.checkForUpdates({QUrl(origin + QStringLiteral("direct/stable.json")), false, mirrorManifest, p},
                            UpdateService::CheckMode::Automatic, UpdateProxy());
    QVERIFY(done.wait(15000));
    QCOMPARE(done.count(), 1);
    QCOMPARE(done.first().first().toString(), QStringLiteral("检查更新失败"));
    // 两条线路各试一次后收手，不来回重试。
    QTest::qWait(500);
    QCOMPARE(done.count(), 1);
    QCOMPARE(countPathsStartingWith(server.requestedPaths(), QStringLiteral("/direct")), 1);
    QCOMPARE(countPathsStartingWith(server.requestedPaths(), QStringLiteral("/mirror/")), 1);
    clearLoopbackUpdateOrigin();
}

void UpdateManifestTest::mirrorProbeReportsAvailability()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    setLoopbackUpdateOrigin(QUrl(server.origin()));
    const QString p = server.origin() + QStringLiteral("mirror/");
    server.route(QStringLiteral("/mirror/"), 200, manifestJson());

    UpdateService service(QStringLiteral("0.2.0"));
    QSignalSpy probed(&service, &UpdateService::mirrorProbed);
    service.probeMirror(p);
    QVERIFY(probed.wait(15000));
    QCOMPARE(probed.count(), 1);
    const QList<QVariant> args = probed.first();
    QCOMPARE(args.at(0).toString(), p);
    QVERIFY(args.at(1).toBool());
    QVERIFY(args.at(2).toInt() >= 0);
    QCOMPARE(args.at(3).toString(), QString());
    clearLoopbackUpdateOrigin();
}

void UpdateManifestTest::mirrorProbeRejectsNonManifestBody()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    setLoopbackUpdateOrigin(QUrl(server.origin()));
    const QString p = server.origin() + QStringLiteral("mirror/");
    server.route(QStringLiteral("/mirror/"), 200, QByteArrayLiteral("<html>"));

    UpdateService service(QStringLiteral("0.2.0"));
    QSignalSpy probed(&service, &UpdateService::mirrorProbed);
    service.probeMirror(p);
    QVERIFY(probed.wait(15000));
    QVERIFY(!probed.first().at(1).toBool());
    QCOMPARE(probed.first().at(3).toString(), QStringLiteral("返回的不是更新信息"));

    server.route(QStringLiteral("/mirror/"), 404, {});
    probed.clear();
    service.probeMirror(p);
    QVERIFY(probed.wait(15000));
    QVERIFY(!probed.first().at(1).toBool());
    QCOMPARE(probed.first().at(3).toString(), QStringLiteral("连接失败"));

    probed.clear();
    service.probeMirror(QStringLiteral("http://example.com/"));
    QVERIFY(probed.count() == 1 || probed.wait(15000));
    QVERIFY(!probed.first().at(1).toBool());
    QCOMPARE(probed.first().at(3).toString(), QStringLiteral("地址无效"));
    clearLoopbackUpdateOrigin();
}

void UpdateManifestTest::autoDownloadOrderRules()
{
    const QString p = QStringLiteral("https://ghfast.top/");
    const QString d;
    // 两边都可用：快的先，之后交替；相等时直连先。
    QCOMPARE(autoDownloadPrefixes(p, 800, 300, 4), (QStringList{p, d, p, d}));
    QCOMPARE(autoDownloadPrefixes(p, 300, 800, 4), (QStringList{d, p, d, p}));
    QCOMPARE(autoDownloadPrefixes(p, 300, 300, 4), (QStringList{d, p, d, p}));
    // 只有一边可用：前 3 次用它，第 4 次试另一边。
    QCOMPARE(autoDownloadPrefixes(p, -1, 300, 4), (QStringList{p, p, p, d}));
    QCOMPARE(autoDownloadPrefixes(p, 300, -1, 4), (QStringList{d, d, d, p}));
    // 都不可用：直连、镜像交替。
    QCOMPARE(autoDownloadPrefixes(p, -1, -1, 4), (QStringList{d, p, d, p}));
    // 没有镜像前缀：全部直连，长度仍是 attempts。
    QCOMPARE(autoDownloadPrefixes(QString(), 300, 100, 4), (QStringList{d, d, d, d}));
    QCOMPARE(autoDownloadPrefixes(QString(), -1, -1, 3), (QStringList{d, d, d}));
    QCOMPARE(autoDownloadPrefixes(p, 300, 800, 0), QStringList());
}

void UpdateManifestTest::probeSourcesReportsEach()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    setLoopbackUpdateOrigin(QUrl(server.origin()));
    const QString fast = server.origin() + QStringLiteral("fast/");
    const QString slow = server.origin() + QStringLiteral("slow/");
    const QString bad = server.origin() + QStringLiteral("bad/");
    const QString hang = server.origin() + QStringLiteral("hang/");
    server.route(QStringLiteral("/fast/"), 200, manifestJson());
    server.route(QStringLiteral("/slow/"), 200, manifestJson(), 200);
    server.route(QStringLiteral("/bad/"), 200, QByteArrayLiteral("<html>blocked</html>"));
    server.routeHang(QStringLiteral("/hang/"));

    UpdateService service(QStringLiteral("0.2.0"));
    QSignalSpy probed(&service, &UpdateService::sourceProbed);
    QSignalSpy finished(&service, &UpdateService::sourceProbesFinished);
    service.probeSources({slow, bad, fast}, 5000, UpdateProxy());
    QVERIFY(finished.wait(15000));
    QCOMPARE(finished.count(), 1);
    QCOMPARE(probed.count(), 3);
    QHash<QString, QList<QVariant>> byPrefix;
    for (const QList<QVariant> &args : probed) byPrefix.insert(args.at(0).toString(), args);
    QCOMPARE(byPrefix.size(), 3);
    QVERIFY(byPrefix.value(fast).at(1).toBool());
    QCOMPARE(byPrefix.value(fast).at(3).toString(), QString());
    QVERIFY(byPrefix.value(slow).at(1).toBool());
    QVERIFY(!byPrefix.value(bad).at(1).toBool());
    QCOMPARE(byPrefix.value(bad).at(3).toString(), QStringLiteral("返回的不是更新信息"));
    // 慢的源自己延迟了 200 ms 才应答；快的不受它拖累。
    QVERIFY(byPrefix.value(slow).at(2).toInt() >= 150);
    QVERIFY(byPrefix.value(fast).at(2).toInt() < byPrefix.value(slow).at(2).toInt());

    // 新一轮取消上一轮：旧请求不再发信号，只有新一轮的结果。
    probed.clear();
    finished.clear();
    service.probeSources({hang}, 400, UpdateProxy());
    service.probeSources({fast}, 5000, UpdateProxy());
    QVERIFY(finished.wait(15000));
    QTest::qWait(800); // 超过旧一轮的超时，旧请求若没被取消此时已经报了「连接超时」
    QCOMPARE(finished.count(), 1);
    QCOMPARE(probed.count(), 1);
    QCOMPARE(probed.first().at(0).toString(), fast);

    // 超时：不应答的源在设定时间附近报「连接超时」。
    probed.clear();
    finished.clear();
    QElapsedTimer clock;
    clock.start();
    service.probeSources({hang}, 400, UpdateProxy());
    QVERIFY(finished.wait(15000));
    QCOMPARE(probed.count(), 1);
    QVERIFY(!probed.first().at(1).toBool());
    QCOMPARE(probed.first().at(3).toString(), QStringLiteral("连接超时"));
    QVERIFY(clock.elapsed() >= 300 && clock.elapsed() < 4000);

    // 无效前缀：不发请求，直接报「地址无效」。
    probed.clear();
    finished.clear();
    service.probeSources({QStringLiteral("http://example.com/")}, 5000, UpdateProxy());
    QVERIFY(finished.count() == 1 || finished.wait(15000));
    QCOMPARE(probed.count(), 1);
    QCOMPARE(probed.first().at(3).toString(), QStringLiteral("地址无效"));
    clearLoopbackUpdateOrigin();
}

namespace {

QJsonObject newerManifestOverrides(const QString &packageUrl, int size = 128)
{
    return {{QStringLiteral("version"), QStringLiteral("0.3.0")},
            {QStringLiteral("download"),
             downloadObject({{QStringLiteral("url"), packageUrl}, {QStringLiteral("size"), size}})}};
}

QString firstPackagePath(const QStringList &paths)
{
    for (const QString &path : paths) {
        if (path.contains(QStringLiteral("pkg.zip"))) return path;
    }
    return {};
}

// 点进度框的「取消」按钮（QProgressDialog::cancel() 本身不发 canceled），让服务干净收尾。
void cancelDownloadDialog()
{
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        auto *dialog = qobject_cast<QProgressDialog *>(widget);
        if (!dialog || !dialog->isVisible()) continue;
        if (auto *button = dialog->findChild<QPushButton *>()) button->click();
    }
}

} // namespace

void UpdateManifestTest::autoDownloadProbesThenStarts_data()
{
    QTest::addColumn<int>("directDelayMs"); // <0 不应答
    QTest::addColumn<int>("mirrorDelayMs");
    QTest::addColumn<bool>("expectDirect");
    QTest::addColumn<bool>("expectWait"); // 有一边不应答，要等满 3 秒的测速超时
    QTest::newRow("neither answers") << -1 << -1 << true << true;
    QTest::newRow("only mirror answers") << -1 << 0 << false << true;
    QTest::newRow("only direct answers") << 0 << -1 << true << true;
    QTest::newRow("mirror faster") << 400 << 0 << false << false;
    QTest::newRow("direct faster") << 0 << 400 << true << false;
}

void UpdateManifestTest::autoDownloadProbesThenStarts()
{
    QFETCH(int, directDelayMs);
    QFETCH(int, mirrorDelayMs);
    QFETCH(bool, expectDirect);
    QFETCH(bool, expectWait);

    FakeHttpServer server;
    QVERIFY(server.isListening());
    setLoopbackUpdateOrigin(QUrl(server.origin()));
    const QString origin = server.origin();
    const QString p = origin + QStringLiteral("mirror/");
    const QUrl mirrorManifest = applyMirror(p, QUrl(QString::fromLatin1(RawManifestUrl)));
    server.route(QStringLiteral("/direct/"), 200,
                 manifestJson(newerManifestOverrides(origin + QStringLiteral("dl/pkg.zip"))));
    // 测速请求的应答：延迟 <0 不应答。安装包请求只关心发到了哪边，应答内容无所谓。
    server.route(QStringLiteral("/directraw/"), 200, manifestJson(), directDelayMs);
    server.route(QStringLiteral("/mirror/"), 200, manifestJson(), mirrorDelayMs);
    server.route(QStringLiteral("/dl/"), 200, QByteArrayLiteral("x"));

    UpdateService service(QStringLiteral("0.2.0"));
    service.setAcceptUpdatesWithoutPrompt(true);
    service.setDirectProbeUrl(QUrl(origin + QStringLiteral("directraw/stable.json")));
    QSignalSpy done(&service, &UpdateService::checkCompleted);
    QSignalSpy notes(&service, &UpdateService::advisory);
    service.checkForUpdates({QUrl(origin + QStringLiteral("direct/stable.json")), false, mirrorManifest, p},
                            UpdateService::CheckMode::Automatic, UpdateProxy());
    QVERIFY(done.wait(15000));
    QCOMPARE(done.first().first().toString(), QStringLiteral("发现新版本 0.3.0"));
    QElapsedTimer clock;
    clock.start();
    QTRY_VERIFY_WITH_TIMEOUT(!firstPackagePath(server.requestedPaths()).isEmpty(), 10000);
    const qint64 waited = clock.elapsed();
    const QString first = firstPackagePath(server.requestedPaths());
    QVERIFY2(first.startsWith(expectDirect ? QStringLiteral("/dl/") : QStringLiteral("/mirror/")),
             qPrintable(first));
    if (expectWait) QVERIFY2(waited >= 2000 && waited < 6000, qPrintable(QString::number(waited)));
    else QVERIFY2(waited < 2500, qPrintable(QString::number(waited)));
    QVERIFY(adviceContains(notes, QStringLiteral("正在比较 GitHub 与镜像的速度…")));
    cancelDownloadDialog();
    clearLoopbackUpdateOrigin();
}

void UpdateManifestTest::nonAutoLinesSkipProbe()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    setLoopbackUpdateOrigin(QUrl(server.origin()));
    const QString origin = server.origin();
    const QString p = origin + QStringLiteral("mirror/");
    const QUrl mirrorManifest = applyMirror(p, QUrl(QString::fromLatin1(RawManifestUrl)));
    const QByteArray manifest = manifestJson(newerManifestOverrides(origin + QStringLiteral("dl/pkg.zip")));
    server.route(QStringLiteral("/direct/"), 200, manifest);
    server.route(QStringLiteral("/mirror/"), 200, manifest);
    server.routeHang(QStringLiteral("/directraw/"));
    server.route(QStringLiteral("/dl/"), 200, QByteArrayLiteral("x"));

    const auto run = [&](const UpdateSources &sources, const QString &expectedPrefix) {
        server.clearRequests();
        UpdateService service(QStringLiteral("0.2.0"));
        service.setAcceptUpdatesWithoutPrompt(true);
        service.setDirectProbeUrl(QUrl(origin + QStringLiteral("directraw/stable.json")));
        QSignalSpy done(&service, &UpdateService::checkCompleted);
        QSignalSpy notes(&service, &UpdateService::advisory);
        service.checkForUpdates(sources,
                                UpdateService::CheckMode::Automatic, UpdateProxy());
        QVERIFY(done.wait(15000));
        QElapsedTimer clock;
        clock.start();
        QTRY_VERIFY_WITH_TIMEOUT(!firstPackagePath(server.requestedPaths()).isEmpty(), 10000);
        // 不测速：很快开始下载，没有测速请求，也没有测速提示。
        QVERIFY2(clock.elapsed() < 2000, qPrintable(QString::number(clock.elapsed())));
        QCOMPARE(countPathsStartingWith(server.requestedPaths(), QStringLiteral("/directraw/")), 0);
        QVERIFY(!adviceContains(notes, QStringLiteral("正在比较 GitHub 与镜像的速度…")));
        const QString first = firstPackagePath(server.requestedPaths());
        QVERIFY2(first.startsWith(expectedPrefix), qPrintable(first));
        cancelDownloadDialog();
    };
    // 总是用镜像：安装包走镜像。
    run({mirrorManifest, true, {}, p}, QStringLiteral("/mirror/"));
    if (QTest::currentTestFailed()) return;
    // 只连 GitHub：没有镜像前缀，清单和安装包都直连，不碰镜像。
    run(UpdateSources::direct(QUrl(origin + QStringLiteral("direct/stable.json"))), QStringLiteral("/dl/"));
    QCOMPARE(countPathsStartingWith(server.requestedPaths(), QStringLiteral("/mirror/")), 0);
    clearLoopbackUpdateOrigin();
}

void UpdateManifestTest::cancelDuringProbeStartsNothing()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    setLoopbackUpdateOrigin(QUrl(server.origin()));
    const QString origin = server.origin();
    const QString p = origin + QStringLiteral("mirror/");
    const QUrl mirrorManifest = applyMirror(p, QUrl(QString::fromLatin1(RawManifestUrl)));
    server.route(QStringLiteral("/direct/"), 200,
                 manifestJson(newerManifestOverrides(origin + QStringLiteral("dl/pkg.zip"))));
    server.routeHang(QStringLiteral("/directraw/"));
    server.routeHang(QStringLiteral("/mirror/"));
    server.route(QStringLiteral("/dl/"), 200, QByteArrayLiteral("x"));

    UpdateService service(QStringLiteral("0.2.0"));
    service.setAcceptUpdatesWithoutPrompt(true);
    service.setDirectProbeUrl(QUrl(origin + QStringLiteral("directraw/stable.json")));
    QSignalSpy done(&service, &UpdateService::checkCompleted);
    service.checkForUpdates({QUrl(origin + QStringLiteral("direct/stable.json")), false, mirrorManifest, p},
                            UpdateService::CheckMode::Automatic, UpdateProxy());
    QVERIFY(done.wait(15000));
    QTest::qWait(500); // 测速进行中
    cancelDownloadDialog();
    QTest::qWait(3800); // 越过原本的 3 秒测速超时
    QVERIFY(firstPackagePath(server.requestedPaths()).isEmpty());
    // 取消后服务可以再次检查更新（不再处于忙碌状态）。
    QSignalSpy again(&service, &UpdateService::checkCompleted);
    service.checkForUpdates({QUrl(origin + QStringLiteral("direct/stable.json")), false, mirrorManifest, p},
                            UpdateService::CheckMode::Automatic, UpdateProxy());
    QVERIFY(again.wait(15000));
    QCOMPARE(again.first().first().toString(), QStringLiteral("发现新版本 0.3.0"));
    cancelDownloadDialog();
    clearLoopbackUpdateOrigin();
}

void UpdateManifestTest::settingsProbeSurvivesDownloadProbe()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    setLoopbackUpdateOrigin(QUrl(server.origin()));
    const QString origin = server.origin();
    const QString p = origin + QStringLiteral("mirror/");
    const QString slowA = origin + QStringLiteral("slowa/");
    const QString slowB = origin + QStringLiteral("slowb/");
    const QUrl mirrorManifest = applyMirror(p, QUrl(QString::fromLatin1(RawManifestUrl)));
    server.route(QStringLiteral("/direct/"), 200,
                 manifestJson(newerManifestOverrides(origin + QStringLiteral("dl/pkg.zip"))));
    // 设置页的一轮测速还在途中（800 ms 后才应答）时，下载前测速开始并结束。
    server.route(QStringLiteral("/slowa/"), 200, manifestJson(), 800);
    server.route(QStringLiteral("/slowb/"), 200, manifestJson(), 900);
    // 下载前测速：直连 300 ms、镜像立刻应答，所以安装包应先走镜像。
    server.route(QStringLiteral("/directraw/"), 200, manifestJson(), 300);
    server.route(QStringLiteral("/mirror/"), 200, manifestJson());
    server.route(QStringLiteral("/dl/"), 200, QByteArrayLiteral("x"));

    UpdateService service(QStringLiteral("0.2.0"));
    service.setAcceptUpdatesWithoutPrompt(true);
    service.setDirectProbeUrl(QUrl(origin + QStringLiteral("directraw/stable.json")));
    QSignalSpy probed(&service, &UpdateService::sourceProbed);
    QSignalSpy finished(&service, &UpdateService::sourceProbesFinished);
    QSignalSpy done(&service, &UpdateService::checkCompleted);
    service.probeSources({slowA, slowB}, 5000, UpdateProxy());
    service.checkForUpdates({QUrl(origin + QStringLiteral("direct/stable.json")), false, mirrorManifest, p},
                            UpdateService::CheckMode::Automatic, UpdateProxy());
    QVERIFY(done.wait(15000));
    QTRY_VERIFY_WITH_TIMEOUT(!firstPackagePath(server.requestedPaths()).isEmpty(), 10000);
    // 下载按自己这一轮的结果开始：镜像更快。
    QVERIFY2(firstPackagePath(server.requestedPaths()).startsWith(QStringLiteral("/mirror/")),
             qPrintable(firstPackagePath(server.requestedPaths())));
    QTRY_VERIFY_WITH_TIMEOUT(finished.count() >= 1, 10000);
    QTest::qWait(300);
    // 设置页那一轮只收到自己的两项结果和一次 finished，没有混入下载前测速的结果。
    QCOMPARE(finished.count(), 1);
    QCOMPARE(probed.count(), 2);
    QStringList got;
    for (const QList<QVariant> &args : probed) {
        got << args.at(0).toString();
        QVERIFY(args.at(1).toBool());
    }
    got.sort();
    QCOMPARE(got, (QStringList{slowA, slowB}));
    cancelDownloadDialog();
    clearLoopbackUpdateOrigin();
}

void UpdateManifestTest::downloadProbeSurvivesSettingsProbe()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    setLoopbackUpdateOrigin(QUrl(server.origin()));
    const QString origin = server.origin();
    const QString p = origin + QStringLiteral("mirror/");
    const QString fast = origin + QStringLiteral("fast/");
    const QUrl mirrorManifest = applyMirror(p, QUrl(QString::fromLatin1(RawManifestUrl)));
    server.route(QStringLiteral("/direct/"), 200,
                 manifestJson(newerManifestOverrides(origin + QStringLiteral("dl/pkg.zip"))));
    server.route(QStringLiteral("/fast/"), 200, manifestJson());
    server.routeHang(QStringLiteral("/directraw/"));
    server.route(QStringLiteral("/mirror/"), 200, manifestJson());
    server.route(QStringLiteral("/dl/"), 200, QByteArrayLiteral("x"));

    UpdateService service(QStringLiteral("0.2.0"));
    service.setAcceptUpdatesWithoutPrompt(true);
    service.setDirectProbeUrl(QUrl(origin + QStringLiteral("directraw/stable.json")));
    QSignalSpy probed(&service, &UpdateService::sourceProbed);
    QSignalSpy finished(&service, &UpdateService::sourceProbesFinished);
    QSignalSpy done(&service, &UpdateService::checkCompleted);
    service.checkForUpdates({QUrl(origin + QStringLiteral("direct/stable.json")), false, mirrorManifest, p},
                            UpdateService::CheckMode::Automatic, UpdateProxy());
    QVERIFY(done.wait(15000));
    QElapsedTimer clock;
    clock.start();
    QTest::qWait(500); // 下载前测速进行中：直连不应答，镜像已应答
    service.probeSources({fast}, 5000, UpdateProxy());
    QVERIFY(finished.wait(15000));
    QCOMPARE(probed.count(), 1);
    QCOMPARE(probed.first().at(0).toString(), fast);
    QVERIFY(firstPackagePath(server.requestedPaths()).isEmpty()); // 下载前测速没被截断
    QTRY_VERIFY_WITH_TIMEOUT(!firstPackagePath(server.requestedPaths()).isEmpty(), 10000);
    QVERIFY2(clock.elapsed() >= 2000, qPrintable(QString::number(clock.elapsed())));
    // 只有镜像可用：安装包走镜像。
    QVERIFY2(firstPackagePath(server.requestedPaths()).startsWith(QStringLiteral("/mirror/")),
             qPrintable(firstPackagePath(server.requestedPaths())));
    QCOMPARE(probed.count(), 1);
    QCOMPARE(finished.count(), 1);
    cancelDownloadDialog();
    clearLoopbackUpdateOrigin();
}

namespace {

QString updateLogFilePath()
{
    return QString::fromUtf8(qgetenv("QQCOM_UPDATE_LOG"));
}

qint64 updateLogSize()
{
    return QFileInfo(updateLogFilePath()).size();
}

// 只取 offset 之后新写的内容，各测试互不干扰。
QString updateLogSince(qint64 offset)
{
    QFile file(updateLogFilePath());
    if (!file.open(QIODevice::ReadOnly)) return {};
    file.seek(offset);
    return QString::fromUtf8(file.readAll());
}

// update.log 的各行去掉时间戳。
QStringList logContents(const QString &log)
{
    QStringList contents;
    for (const QString &line : log.split(QLatin1Char('\n'), Qt::SkipEmptyParts))
        contents << line.trimmed().section(QLatin1Char(' '), 1);
    return contents;
}

QString lastLine(const QString &log)
{
    const QStringList contents = logContents(log);
    return contents.isEmpty() ? QString() : contents.last();
}

// 内容含 marker 的第一行的下一行，没有时为空串。
QString lineAfter(const QString &log, const QString &marker)
{
    const QStringList contents = logContents(log);
    for (qsizetype i = 0; i + 1 < contents.size(); ++i) {
        if (contents.at(i).contains(marker)) return contents.at(i + 1);
    }
    return {};
}

// 更新服务把每行 update.log 同时打到 qWarning；offscreen 平台对弹出的进度框和提示框另有几条
// 「不支持 raise()」之类的提示。用这个的用例从 update.log 里读日志行，这两种都不再出现在测试输出里；
// 别的消息照常交给 QtTest。
class QuietUpdateOutput final
{
public:
    QuietUpdateOutput() { s_previous = qInstallMessageHandler(&QuietUpdateOutput::handle); }
    ~QuietUpdateOutput() { qInstallMessageHandler(s_previous); }
    QuietUpdateOutput(const QuietUpdateOutput &) = delete;
    QuietUpdateOutput &operator=(const QuietUpdateOutput &) = delete;

private:
    static void handle(QtMsgType type, const QMessageLogContext &context, const QString &message)
    {
        if (type == QtWarningMsg
            && (message.startsWith(QLatin1String("QQCom-plus update:"))
                || message.startsWith(QLatin1String("This plugin does not support "))
                || message.startsWith(QLatin1String("QFontDatabase: Cannot find font directory "))))
            return;
        if (s_previous) s_previous(type, context, message);
    }

    static inline QtMessageHandler s_previous = nullptr;
};

// 更新服务弹出的提示框（非模态，关闭时删除）里文字相同的那个。
QMessageBox *updateNotice(const QString &text)
{
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        auto *box = qobject_cast<QMessageBox *>(widget);
        if (box && box->isVisible() && box->text() == text) return box;
    }
    return nullptr;
}

void closeUpdateNotices()
{
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        if (auto *box = qobject_cast<QMessageBox *>(widget); box && box->isVisible()) box->close();
    }
}

} // namespace

// 2.1.0 及更早的包把更新记录叫「固件更新记录.md」。升级后新旧两份并存时删旧的那份；
// 只有旧名字那份（没升级过的旧目录）时不动，同名的目录也不动；内容不是本程序更新记录的同名文件
// （用户自己别的项目的文档）同样不动。
void UpdateManifestTest::removesLegacyNotesOnlyBesideNewOnes()
{
    const QString current = QStringLiteral("更新记录.md");
    const QString legacy = QStringLiteral("固件更新记录.md");
    const auto write = [](const QString &path, const QByteArray &text) {
        QFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(text) == text.size();
    };

    QTemporaryDir both;
    QVERIFY(both.isValid());
    const QByteArray shipped = QByteArrayLiteral("# QQCom-plus-2.1.0-win64\r\n\r\n1.old\r\n");
    QVERIFY(write(both.filePath(current), "# QQCom-plus-2.1.1-win64\r\n"));
    QVERIFY(write(both.filePath(legacy), shipped));
    QVERIFY(write(both.filePath(QStringLiteral("notes.txt")), "local"));
    const qint64 logStart = updateLogSize();
    QVERIFY(UpdateService::removeLegacyNotes(both.path()));
    QVERIFY(!QFileInfo::exists(both.filePath(legacy)));
    QVERIFY(QFileInfo::exists(both.filePath(current)));
    QVERIFY(QFileInfo::exists(both.filePath(QStringLiteral("notes.txt"))));
    QVERIFY(updateLogSince(logStart).contains(QStringLiteral("legacy notes removed")));
    // 已经清过：再调一次什么都不做。
    QVERIFY(!UpdateService::removeLegacyNotes(both.path()));

    QTemporaryDir onlyLegacy;
    QVERIFY(onlyLegacy.isValid());
    QVERIFY(write(onlyLegacy.filePath(legacy), shipped));
    QVERIFY(!UpdateService::removeLegacyNotes(onlyLegacy.path()));
    QVERIFY(QFileInfo::exists(onlyLegacy.filePath(legacy)));

    // 同名但不是本程序发的那份：别的项目的固件更新记录、空文件，都留着。
    for (const QByteArray &foreign : {QByteArrayLiteral("# XX 设备固件更新记录\n\nV1.0\n"), QByteArray(),
             QByteArrayLiteral("notes about # QQCom-plus-2.1.0-win64\n")}) {
        QTemporaryDir other;
        QVERIFY(other.isValid());
        QVERIFY(write(other.filePath(current), "# QQCom-plus-2.1.1-win64\r\n"));
        QVERIFY(write(other.filePath(legacy), foreign));
        QVERIFY(!UpdateService::removeLegacyNotes(other.path()));
        QVERIFY(QFileInfo::exists(other.filePath(legacy)));
    }
    // 带 BOM、前面有空行的仍认得出来。
    QTemporaryDir withBom;
    QVERIFY(withBom.isValid());
    QVERIFY(write(withBom.filePath(current), "# QQCom-plus-2.1.1-win64\r\n"));
    QVERIFY(write(withBom.filePath(legacy), QByteArrayLiteral("\xEF\xBB\xBF\r\n") + shipped));
    QVERIFY(UpdateService::removeLegacyNotes(withBom.path()));
    QVERIFY(!QFileInfo::exists(withBom.filePath(legacy)));

    QTemporaryDir folder;
    QVERIFY(folder.isValid());
    QVERIFY(write(folder.filePath(current), "new"));
    QVERIFY(QDir(folder.path()).mkdir(legacy));
    QVERIFY(write(folder.filePath(legacy + QStringLiteral("/keep.txt")), "keep"));
    QVERIFY(!UpdateService::removeLegacyNotes(folder.path()));
    QVERIFY(QFileInfo::exists(folder.filePath(legacy + QStringLiteral("/keep.txt"))));

    QTemporaryDir empty;
    QVERIFY(empty.isValid());
    QVERIFY(!UpdateService::removeLegacyNotes(empty.path()));
    QVERIFY(!UpdateService::removeLegacyNotes(empty.filePath(QStringLiteral("missing"))));
}

void UpdateManifestTest::stalledDownloadLogsStall()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    setLoopbackUpdateOrigin(QUrl(server.origin()));
    const QString origin = server.origin();
    // 清单与应答都说 1 MB，只发 256 KB 就不再发：10 秒没有新字节会被判为卡住。
    server.route(QStringLiteral("/direct/"), 200,
                 manifestJson(newerManifestOverrides(origin + QStringLiteral("dl/pkg.zip"), 1024 * 1024)));
    server.routeStall(QStringLiteral("/dl/"), 1024 * 1024, QByteArray(256 * 1024, 'x'));

    const qint64 logStart = updateLogSize();
    UpdateService service(QStringLiteral("0.2.0"));
    service.setAcceptUpdatesWithoutPrompt(true);
    QSignalSpy done(&service, &UpdateService::checkCompleted);
    service.checkForUpdates(UpdateSources::direct(QUrl(origin + QStringLiteral("direct/stable.json"))),
                            UpdateService::CheckMode::Automatic, UpdateProxy());
    QVERIFY(done.wait(15000));
    QTRY_VERIFY_WITH_TIMEOUT(updateLogSince(logStart).contains(QStringLiteral("retry 2/4 after")), 25000);
    cancelDownloadDialog();
    const QString log = updateLogSince(logStart);
    // 卡住时长是产品默认的 10 秒：中断那一刻已经这么久没有新字节。定时器可能早到约 5%，机器忙时会晚到。
    const QRegularExpressionMatch stall =
        QRegularExpression(QStringLiteral(R"(stall abort received \d+/\d+ idle (\d+) ms)")).match(log);
    QVERIFY2(stall.hasMatch(), qPrintable(log));
    const qint64 idleMs = stall.captured(1).toLongLong();
    QVERIFY2(idleMs >= 9000 && idleMs <= 14000, qPrintable(QStringLiteral("idle %1 ms\n").arg(idleMs) + log));
    QVERIFY2(log.contains(QStringLiteral("retry 2/4 after stall")), qPrintable(log));
    QVERIFY2(!log.contains(QStringLiteral("retry 2/4 after error")), qPrintable(log));
    QVERIFY2(logContents(log).contains(QStringLiteral("stalled package HTTP 200 aborted")), qPrintable(log));
    clearLoopbackUpdateOrigin();
}

void UpdateManifestTest::updateLogRecordsAcceptanceAndHash()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    setLoopbackUpdateOrigin(QUrl(server.origin()));
    const QString origin = server.origin();
    server.route(QStringLiteral("/direct/"), 200,
                 manifestJson(newerManifestOverrides(origin + QStringLiteral("dl/pkg.zip"))));
    // 清单声明 128 字节、全 a 的 SHA-256；实际只给 1 字节，校验必然不符。
    server.route(QStringLiteral("/dl/"), 200, QByteArrayLiteral("x"));

    const qint64 logStart = updateLogSize();
    UpdateService service(QStringLiteral("0.2.0"));
    service.setAcceptUpdatesWithoutPrompt(true);
    QSignalSpy done(&service, &UpdateService::checkCompleted);
    service.checkForUpdates(UpdateSources::direct(QUrl(origin + QStringLiteral("direct/stable.json"))),
                            UpdateService::CheckMode::Automatic, UpdateProxy());
    QVERIFY(done.wait(15000));
    QTRY_VERIFY_WITH_TIMEOUT(updateLogSince(logStart).contains(QStringLiteral("package size or SHA-256 mismatch")),
                             10000);
    cancelDownloadDialog();
    const QString log = updateLogSince(logStart);
    QCOMPARE(log.count(QStringLiteral("accepted automatically")), 1);
    QVERIFY2(!log.contains(QStringLiteral("confirmed by user")), qPrintable(log));
    const QString actual = QString::fromLatin1(
        QCryptographicHash::hash(QByteArrayLiteral("x"), QCryptographicHash::Sha256).toHex());
    const QString expected = QString(64, QLatin1Char('a'));
    const QString verify = QStringLiteral("package verify size expected 128 actual 1 sha256 expected %1 actual %2")
                               .arg(expected, actual);
    QVERIFY2(log.contains(verify), qPrintable(log));
    clearLoopbackUpdateOrigin();
}

void UpdateManifestTest::updateLogTimestampsCarryOffset()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    setLoopbackUpdateOrigin(QUrl(server.origin()));
    const QString origin = server.origin();
    server.route(QStringLiteral("/direct/"), 200, manifestJson());

    const qint64 logStart = updateLogSize();
    UpdateService service(QStringLiteral("0.2.0"));
    QSignalSpy done(&service, &UpdateService::checkCompleted);
    service.checkForUpdates(UpdateSources::direct(QUrl(origin + QStringLiteral("direct/stable.json"))),
                            UpdateService::CheckMode::Automatic, UpdateProxy());
    QVERIFY(done.wait(15000));
    const QStringList lines = updateLogSince(logStart).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QVERIFY(lines.size() >= 2);
    const QRegularExpression stamp(
        QStringLiteral(R"(^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{3}(Z|[+-]\d{2}:\d{2}) \S)"));
    for (const QString &line : lines) QVERIFY2(stamp.match(line).hasMatch(), qPrintable(line));
    clearLoopbackUpdateOrigin();
}

void UpdateManifestTest::proxySettingsRoundTrip()
{
    // 偏好经两个回调读写，这里用哈希表当存储。
    QVariantHash store;
    const auto value = [&store](const QString &key) { return store.value(key); };
    const auto setValue = [&store](const QString &key, const QVariant &v) { store.insert(key, v); };
    const QString modeKey = QStringLiteral("update/proxyMode");
    const QString typeKey = QStringLiteral("update/proxyType");
    const QString hostKey = QStringLiteral("update/proxyHost");
    const QString portKey = QStringLiteral("update/proxyPort");

    // 什么都没存：使用系统代理、HTTP，地址与端口未填。只有自定义要求填全。
    const UpdateProxy defaults = readUpdateProxy(value);
    QCOMPARE(defaults.mode, UpdateProxy::Mode::System);
    QCOMPARE(defaults.type, UpdateProxy::Type::Http);
    QCOMPARE(defaults.host, QString());
    QCOMPARE(defaults.port, 0);
    QCOMPARE(defaults, UpdateProxy());
    QVERIFY(defaults.isComplete());

    // 四个键一起写，读回来相等；键名与存的值逐字。
    UpdateProxy custom;
    custom.mode = UpdateProxy::Mode::Custom;
    custom.type = UpdateProxy::Type::Socks5;
    custom.host = QStringLiteral("127.0.0.1");
    custom.port = 7890;
    QVERIFY(custom.isComplete());
    writeUpdateProxy(custom, setValue);
    QCOMPARE(store.size(), 4);
    QCOMPARE(store.value(modeKey).toString(), QStringLiteral("custom"));
    QCOMPARE(store.value(typeKey).toString(), QStringLiteral("socks5"));
    QCOMPARE(store.value(hostKey).toString(), QStringLiteral("127.0.0.1"));
    QCOMPARE(store.value(portKey).toInt(), 7890);
    QCOMPARE(readUpdateProxy(value), custom);

    // 另两种模式同样往返；地址去首尾空白，空端口写成 0。
    UpdateProxy none;
    none.mode = UpdateProxy::Mode::None;
    none.host = QStringLiteral("  proxy.lan  ");
    writeUpdateProxy(none, setValue);
    QCOMPARE(store.size(), 4);
    QCOMPARE(store.value(modeKey).toString(), QStringLiteral("none"));
    QCOMPARE(store.value(typeKey).toString(), QStringLiteral("http"));
    QCOMPARE(store.value(hostKey).toString(), QStringLiteral("proxy.lan"));
    QCOMPARE(store.value(portKey).toInt(), 0);
    const UpdateProxy noneRead = readUpdateProxy(value);
    QCOMPARE(noneRead.mode, UpdateProxy::Mode::None);
    QCOMPARE(noneRead.host, QStringLiteral("proxy.lan"));
    QCOMPARE(noneRead.port, 0);
    writeUpdateProxy(UpdateProxy(), setValue);
    QCOMPARE(store.value(modeKey).toString(), QStringLiteral("system"));
    QCOMPARE(readUpdateProxy(value), UpdateProxy());

    // 经真正的 ini 文件：端口读回来是字符串，照样认得。
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString iniPath = dir.filePath(QStringLiteral("proxy.ini"));
    {
        QSettings ini(iniPath, QSettings::IniFormat);
        writeUpdateProxy(custom, [&ini](const QString &key, const QVariant &v) { ini.setValue(key, v); });
        ini.sync();
        QCOMPARE(ini.status(), QSettings::NoError);
    }
    {
        const QSettings ini(iniPath, QSettings::IniFormat);
        QCOMPARE(readUpdateProxy([&ini](const QString &key) { return ini.value(key); }), custom);
    }

    // 手改坏的值：未知模式按系统代理，未知类型按 HTTP，端口不是 1–65535 的整数按未填。
    store = {{modeKey, QStringLiteral("socks")}, {typeKey, QStringLiteral("ftp")},
             {hostKey, QStringLiteral(" h ")}, {portKey, 70000}};
    const UpdateProxy broken = readUpdateProxy(value);
    QCOMPARE(broken.mode, UpdateProxy::Mode::System);
    QCOMPARE(broken.type, UpdateProxy::Type::Http);
    QCOMPARE(broken.host, QStringLiteral("h"));
    QCOMPARE(broken.port, 0);
    for (const QVariant &port : {QVariant(0), QVariant(-1), QVariant(65536), QVariant(QStringLiteral("abc")),
                                 QVariant(QStringLiteral("80x")), QVariant(QStringLiteral("70000"))}) {
        store.insert(portKey, port);
        QVERIFY2(readUpdateProxy(value).port == 0, qPrintable(port.toString()));
    }
    store.insert(portKey, QStringLiteral("65535"));
    QCOMPARE(readUpdateProxy(value).port, 65535);
    store.insert(portKey, 1);
    QCOMPARE(readUpdateProxy(value).port, 1);

    // 自定义缺地址或端口就不算填全；别的模式不看这两项。比较时四项都算。
    UpdateProxy partial = custom;
    partial.port = 0;
    QVERIFY(!partial.isComplete());
    partial = custom;
    partial.host = QStringLiteral("   ");
    QVERIFY(!partial.isComplete());
    partial.mode = UpdateProxy::Mode::None;
    QVERIFY(partial.isComplete());
    UpdateProxy other = custom;
    QVERIFY(other == custom);
    other.type = UpdateProxy::Type::Http;
    QVERIFY(other != custom);
    other = custom;
    other.host = QStringLiteral("127.0.0.2");
    QVERIFY(other != custom);
    other = custom;
    other.port = 7891;
    QVERIFY(other != custom);
}

// 代理地址只能是裸主机：带 ://、/、方括号，或只有一个冒号（host:port）都算没填全；
// 多于一个冒号按 IPv6 字面量放行。手改的偏好也走这条判断。
void UpdateManifestTest::proxyHostMustBeBareHost()
{
    UpdateProxy proxy;
    proxy.mode = UpdateProxy::Mode::Custom;
    proxy.port = 7890;
    for (const QString &bad : {QStringLiteral("http://127.0.0.1"), QStringLiteral("127.0.0.1:7890"),
                               QStringLiteral("proxy.lan/path"), QStringLiteral("proxy.lan/"),
                               QStringLiteral("socks5://proxy.lan:1080"), QStringLiteral("host:"),
                               QStringLiteral("[::1]")}) {
        proxy.host = bad;
        QVERIFY2(!proxy.isComplete(), qPrintable(bad));
    }
    for (const QString &good : {QStringLiteral("127.0.0.1"), QStringLiteral("proxy.lan"), QStringLiteral("::1"),
                                QStringLiteral("fe80::1"), QStringLiteral(" proxy.lan ")}) {
        proxy.host = good;
        QVERIFY2(proxy.isComplete(), qPrintable(good));
    }
    // 其余模式不看地址。
    proxy.host = QStringLiteral("http://127.0.0.1");
    proxy.mode = UpdateProxy::Mode::None;
    QVERIFY(proxy.isComplete());
    // 偏好里手改成这样：读回来的地址原样保留，但不算填全。
    const auto value = [](const QString &key) {
        if (key == QLatin1String("update/proxyMode")) return QVariant(QStringLiteral("custom"));
        if (key == QLatin1String("update/proxyHost")) return QVariant(QStringLiteral("127.0.0.1:7890"));
        if (key == QLatin1String("update/proxyPort")) return QVariant(7890);
        return QVariant();
    };
    QVERIFY(!readUpdateProxy(value).isComplete());
}

// 回环自测来源（--local-update-source）是本机自测，不是真正的更新请求：不管偏好里配了什么代理，
// 一律不经代理；非自测来源（含 QQCOM_OTA_MANIFEST_URL）照设置走。
void UpdateManifestTest::loopbackSelfTestIgnoresProxy()
{
    UpdateProxy custom;
    custom.mode = UpdateProxy::Mode::Custom;
    custom.type = UpdateProxy::Type::Socks5;
    custom.host = QStringLiteral("proxy.lan");
    custom.port = 7890;
    UpdateProxy system;
    UpdateProxy none;
    none.mode = UpdateProxy::Mode::None;

    for (const UpdateProxy &configured : {custom, system, none}) {
        const UpdateProxy forced = proxyForUpdateSource(configured, true);
        QCOMPARE(forced.mode, UpdateProxy::Mode::None);
        QVERIFY(forced.isComplete());
        QVERIFY(proxyForUpdateSource(configured, false) == configured);
    }
    // 没填全的自定义代理在自测来源下也不会挡住检查。
    UpdateProxy incomplete = custom;
    incomplete.host.clear();
    QVERIFY(proxyForUpdateSource(incomplete, true).isComplete());
    QVERIFY(!proxyForUpdateSource(incomplete, false).isComplete());
}

namespace {

// 先占一个系统分配的回环端口再关掉：之后连它会被拒绝。
quint16 closedLoopbackPort()
{
    QTcpServer server;
    if (!server.listen(QHostAddress::LocalHost, 0)) return 0;
    const quint16 port = server.serverPort();
    server.close();
    return port;
}

UpdateProxy customProxy(quint16 port)
{
    UpdateProxy proxy;
    proxy.mode = UpdateProxy::Mode::Custom;
    proxy.type = UpdateProxy::Type::Http;
    proxy.host = QStringLiteral("127.0.0.1");
    proxy.port = port;
    return proxy;
}

// 每查一次系统代理，更新服务记一行 `proxy <地址> -> <结果>`。
const QRegularExpression &systemLookupLine()
{
    static const QRegularExpression line(QStringLiteral(R"(proxy \S+ -> )"));
    return line;
}

} // namespace

void UpdateManifestTest::customProxyIsMandatory()
{
    FakeHttpServer target;
    // 当 HTTP 代理用：代理收到的请求行是完整地址（GET http://127.0.0.1:<端口>/... HTTP/1.1），
    // 这里按完整地址的前缀应答，内容与目标本该给的一样。
    FakeHttpServer proxy;
    QVERIFY(target.isListening() && proxy.isListening());
    setLoopbackUpdateOrigin(QUrl(target.origin()));
    const QString origin = target.origin();
    const QString p = origin + QStringLiteral("mirror/");
    const QUrl mirrorManifest = applyMirror(p, QUrl(QString::fromLatin1(RawManifestUrl)));
    const QString manifestUrl = origin + QStringLiteral("direct/stable.json");
    const QByteArray newer = manifestJson(newerManifestOverrides(origin + QStringLiteral("dl/pkg.zip")));
    const auto serve = [&](FakeHttpServer &server, const QString &base) {
        server.route(base + QStringLiteral("direct/"), 200, manifestJson());
        server.route(base + QStringLiteral("newer/"), 200, newer);
        server.route(base + QStringLiteral("directraw/"), 200, manifestJson());
        server.route(base + QStringLiteral("mirror/"), 200, manifestJson());
        server.route(base + QStringLiteral("dl/"), 200, QByteArrayLiteral("x"));
    };
    serve(target, QStringLiteral("/"));
    serve(proxy, origin);
    const auto targetUntouched = [&target] {
        return target.requestedPaths().isEmpty() ? QByteArray()
                                                 : target.requestedPaths().join(QLatin1Char(' ')).toUtf8();
    };

    const UpdateProxy custom = customProxy(proxy.port());
    UpdateService service(QStringLiteral("0.2.0"));
    service.setAcceptUpdatesWithoutPrompt(true);
    service.setDirectProbeUrl(QUrl(origin + QStringLiteral("directraw/stable.json")));
    QSignalSpy done(&service, &UpdateService::checkCompleted);
    QSignalSpy probed(&service, &UpdateService::sourceProbed);
    QSignalSpy finished(&service, &UpdateService::sourceProbesFinished);

    // 清单经代理：代理收到完整地址，目标一次都没被直接访问，也没去查系统代理。
    qint64 logStart = updateLogSize();
    service.checkForUpdates(UpdateSources::direct(QUrl(manifestUrl)), UpdateService::CheckMode::Automatic, custom);
    QVERIFY(done.wait(15000));
    QCOMPARE(done.first().first().toString(), QStringLiteral("已是最新版本"));
    QCOMPARE(proxy.requestedPaths(), QStringList{manifestUrl});
    QVERIFY2(targetUntouched().isEmpty(), targetUntouched().constData());
    QString log = updateLogSince(logStart);
    QVERIFY2(log.contains(QStringLiteral("proxy mode custom http 127.0.0.1:%1").arg(proxy.port())), qPrintable(log));
    QVERIFY2(!log.contains(systemLookupLine()), qPrintable(log));

    // 一键测速同样经代理：GitHub 直连那一项和镜像那一项都是。
    proxy.clearRequests();
    service.probeSources({QString(), p}, 5000, custom);
    QVERIFY(finished.wait(15000));
    QCOMPARE(probed.count(), 2);
    for (const QList<QVariant> &args : probed) QVERIFY2(args.at(1).toBool(), qPrintable(args.at(3).toString()));
    QCOMPARE(countPathsStartingWith(proxy.requestedPaths(), origin + QStringLiteral("directraw/")), 1);
    QCOMPARE(countPathsStartingWith(proxy.requestedPaths(), p), 1);
    QVERIFY2(targetUntouched().isEmpty(), targetUntouched().constData());

    // 自动线路发现新版本：下载前测速和安装包也都经代理。安装包连接对任何地址都走 CONNECT 隧道。
    proxy.clearRequests();
    done.clear();
    service.checkForUpdates({QUrl(origin + QStringLiteral("newer/stable.json")), false, mirrorManifest, p},
                            UpdateService::CheckMode::Automatic, custom);
    QVERIFY(done.wait(15000));
    QCOMPARE(done.first().first().toString(), QStringLiteral("发现新版本 0.3.0"));
    const QByteArray tunnel = "CONNECT 127.0.0.1:" + QByteArray::number(target.port()) + " HTTP/1.1";
    QTRY_VERIFY_WITH_TIMEOUT(proxy.requestLines().contains(tunnel), 10000);
    const qint64 cancelLogStart = updateLogSize();
    cancelDownloadDialog();
    QCOMPARE(countPathsStartingWith(proxy.requestedPaths(), origin + QStringLiteral("directraw/")), 1);
    QCOMPARE(countPathsStartingWith(proxy.requestedPaths(), mirrorManifest.toString()), 1);
    QVERIFY2(targetUntouched().isEmpty(), targetUntouched().constData());

    // 代理端口没人监听：检查失败（自动线路两份清单都经代理、都失败），测速报连接失败，都不改为直连。
    const quint16 closedPort = closedLoopbackPort();
    QVERIFY(closedPort != 0);
    const UpdateProxy refused = customProxy(closedPort);
    proxy.clearRequests();
    done.clear();
    logStart = updateLogSize();
    service.checkForUpdates({QUrl(manifestUrl), false, mirrorManifest, p}, UpdateService::CheckMode::Automatic,
                            refused);
    QVERIFY(done.wait(15000));
    QCOMPARE(done.count(), 1);
    QCOMPARE(done.first().first().toString(), QStringLiteral("检查更新失败"));
    log = updateLogSince(logStart);
    QVERIFY2(log.contains(QStringLiteral("retry via mirror")), qPrintable(log));
    // 取消的下载收尾时，迟到的信号不能算到紧接着开始的这次检查头上（不能出现清单地址的 HTTP 0 响应行）。
    const QString sinceCancel = updateLogSince(cancelLogStart);
    QVERIFY2(!sinceCancel.contains(QStringLiteral("response HTTP 0 ")), qPrintable(sinceCancel));
    probed.clear();
    finished.clear();
    service.probeSources({QString(), p}, 5000, refused);
    QVERIFY(finished.count() == 1 || finished.wait(15000));
    QCOMPARE(probed.count(), 2);
    for (const QList<QVariant> &args : probed) {
        QVERIFY(!args.at(1).toBool());
        QCOMPARE(args.at(3).toString(), QStringLiteral("连接失败"));
    }
    QVERIFY(proxy.requestedPaths().isEmpty());
    QVERIFY2(targetUntouched().isEmpty(), targetUntouched().constData());

    // 自定义没填全（只有手改配置才会出现）：一个请求都不发，记下原因，检查和测速都按失败报。
    UpdateProxy incomplete = custom;
    incomplete.port = 0;
    done.clear();
    probed.clear();
    finished.clear();
    logStart = updateLogSize();
    service.checkForUpdates(UpdateSources::direct(QUrl(manifestUrl)), UpdateService::CheckMode::Automatic,
                            incomplete);
    QVERIFY(done.count() == 1 || done.wait(15000));
    QCOMPARE(done.first().first().toString(), QStringLiteral("检查更新失败"));
    service.probeSources({QString(), p}, 5000, incomplete);
    QVERIFY(finished.count() == 1 || finished.wait(15000));
    QCOMPARE(probed.count(), 2);
    for (const QList<QVariant> &args : probed) {
        QVERIFY(!args.at(1).toBool());
        QCOMPARE(args.at(3).toString(), QStringLiteral("连接失败"));
    }
    QTest::qWait(300); // 真有请求发出的话，回环上早就到了
    QVERIFY(proxy.requestedPaths().isEmpty());
    QVERIFY2(targetUntouched().isEmpty(), targetUntouched().constData());
    log = updateLogSince(logStart);
    QCOMPARE(log.count(QStringLiteral("proxy mode custom without host or port")), 2);
    clearLoopbackUpdateOrigin();
}

void UpdateManifestTest::noProxyIgnoresSystemProxy()
{
    FakeHttpServer target;
    FakeHttpServer proxy; // 当 HTTP 代理用，见 customProxyIsMandatory
    QVERIFY(target.isListening() && proxy.isListening());
    setLoopbackUpdateOrigin(QUrl(target.origin()));
    const QString origin = target.origin();
    const QString p = origin + QStringLiteral("mirror/");
    const QString manifestUrl = origin + QStringLiteral("direct/stable.json");
    target.route(QStringLiteral("/direct/"), 200, manifestJson());
    target.route(QStringLiteral("/mirror/"), 200, manifestJson());
    proxy.route(origin, 200, manifestJson());
    // 测不了的一种情形：Qt 对回环目标根本不查应用级代理（6.10 实测，应用级代理和代理工厂都一样），
    // 「不使用代理」若退回 Qt 的默认代理，在这里也照样直连。这一点由 proxyModesConfigureNetworkManager
    // 直接检查 manager 的配置；这里用两处正对照确认请求确实没走代理、也没查系统代理。
    UpdateProxy none;
    none.mode = UpdateProxy::Mode::None;

    UpdateService service(QStringLiteral("0.2.0"));
    QSignalSpy done(&service, &UpdateService::checkCompleted);
    QSignalSpy probed(&service, &UpdateService::sourceProbed);
    QSignalSpy finished(&service, &UpdateService::sourceProbesFinished);

    // 正对照一：同一个服务按自定义代理检查，假代理确实收到请求、目标没被直接访问。
    service.checkForUpdates(UpdateSources::direct(QUrl(manifestUrl)), UpdateService::CheckMode::Automatic,
                            customProxy(proxy.port()));
    QVERIFY(done.wait(15000));
    QCOMPARE(proxy.requestedPaths(), QStringList{manifestUrl});
    QVERIFY(target.requestedPaths().isEmpty());

    // 不使用代理：直连目标，假代理一次都没收到，也没有查系统代理。
    proxy.clearRequests();
    done.clear();
    qint64 logStart = updateLogSize();
    service.checkForUpdates(UpdateSources::direct(QUrl(manifestUrl)), UpdateService::CheckMode::Automatic, none);
    QVERIFY(done.wait(15000));
    QCOMPARE(done.first().first().toString(), QStringLiteral("已是最新版本"));
    QCOMPARE(target.requestedPaths(), QStringList{QStringLiteral("/direct/stable.json")});
    QVERIFY(proxy.requestedPaths().isEmpty());
    QString log = updateLogSince(logStart);
    QVERIFY2(log.contains(QStringLiteral("proxy mode none")), qPrintable(log));
    QVERIFY2(!log.contains(systemLookupLine()), qPrintable(log));

    // 一键测速同样直连。
    target.clearRequests();
    logStart = updateLogSize();
    service.probeSources({p}, 5000, none);
    QVERIFY(finished.wait(15000));
    QCOMPARE(probed.count(), 1);
    QVERIFY(probed.first().at(1).toBool());
    QCOMPARE(countPathsStartingWith(target.requestedPaths(), QStringLiteral("/mirror/")), 1);
    QVERIFY(proxy.requestedPaths().isEmpty());
    log = updateLogSince(logStart);
    QVERIFY2(log.contains(QStringLiteral("proxy mode none")), qPrintable(log));
    QVERIFY2(!log.contains(systemLookupLine()), qPrintable(log));

    // 正对照二：使用系统代理时每个请求都查一次系统代理并记下 `proxy <地址> -> ...`，
    // 上面没有这一行才说明「不使用代理」确实没走系统代理。
    done.clear();
    logStart = updateLogSize();
    service.checkForUpdates(UpdateSources::direct(QUrl(manifestUrl)), UpdateService::CheckMode::Automatic,
                            UpdateProxy());
    QVERIFY(done.wait(15000));
    log = updateLogSince(logStart);
    QVERIFY2(log.contains(QStringLiteral("proxy %1 -> ").arg(manifestUrl)), qPrintable(log));
    QVERIFY2(!log.contains(QStringLiteral("proxy mode")), qPrintable(log));
    clearLoopbackUpdateOrigin();
}

// 更新服务配置 manager 用的就是 configureUpdateProxy。回环上分不出「明确不用代理」和「Qt 的默认代理」，
// 这里直接看配置：不使用代理与自定义代理都是明确的代理、不带工厂；使用系统代理装工厂。
void UpdateManifestTest::proxyModesConfigureNetworkManager()
{
    UpdateProxy none;
    none.mode = UpdateProxy::Mode::None;
    {
        QNetworkAccessManager manager;
        UpdateProxy current;
        QVERIFY(configureUpdateProxy(&manager, &current, none));
        QCOMPARE(manager.proxy().type(), QNetworkProxy::NoProxy);
        QVERIFY(manager.proxyFactory() == nullptr);
        QCOMPARE(current.mode, UpdateProxy::Mode::None);
    }
    for (const UpdateProxy::Type type : {UpdateProxy::Type::Http, UpdateProxy::Type::Socks5}) {
        QNetworkAccessManager manager;
        UpdateProxy current;
        UpdateProxy custom = customProxy(7890);
        custom.type = type;
        custom.host = QStringLiteral(" proxy.lan ");
        QVERIFY(configureUpdateProxy(&manager, &current, custom));
        QCOMPARE(manager.proxy().type(),
                 type == UpdateProxy::Type::Socks5 ? QNetworkProxy::Socks5Proxy : QNetworkProxy::HttpProxy);
        QCOMPARE(manager.proxy().hostName(), QStringLiteral("proxy.lan"));
        QCOMPARE(manager.proxy().port(), quint16(7890));
        QVERIFY(manager.proxyFactory() == nullptr);
    }
    {
        // current 记的是 manager 现在的配置，与要的相同就不动；新建的 manager 先配成不使用代理，再换回系统代理。
        QNetworkAccessManager manager;
        UpdateProxy current;
        QVERIFY(configureUpdateProxy(&manager, &current, none));
        QVERIFY(configureUpdateProxy(&manager, &current, UpdateProxy()));
        QVERIFY(manager.proxyFactory() != nullptr);
        QCOMPARE(manager.proxy().type(), QNetworkProxy::DefaultProxy);
        QCOMPARE(current, UpdateProxy());
    }
    {
        // 自定义没填全：返回 false，manager 与 current 都不动。
        QNetworkAccessManager manager;
        UpdateProxy current;
        QVERIFY(configureUpdateProxy(&manager, &current, none));
        UpdateProxy incomplete = customProxy(0);
        QVERIFY(!configureUpdateProxy(&manager, &current, incomplete));
        QCOMPARE(manager.proxy().type(), QNetworkProxy::NoProxy);
        QVERIFY(manager.proxyFactory() == nullptr);
        QCOMPARE(current.mode, UpdateProxy::Mode::None);
    }
}

// 安装包连接的代理：三种模式都给出明确的决定。查询系统代理用注入的函数，不读这台机器的设置。
void UpdateManifestTest::socketProxyForMapsModes()
{
    const QuietUpdateOutput quiet;
    const QUrl url(QStringLiteral("https://github.com/hyb-oyqq/QQCom-plus/releases/download/v0.3.0/"
                                  "QQCom-plus-0.3.0-win64.zip"));
    QList<QNetworkProxy> answer;
    QList<QUrl> queried;
    const auto lookup = [&answer, &queried](const QNetworkProxyQuery &query) {
        queried << query.url();
        return answer;
    };

    // 不使用代理、自定义代理：不查系统代理，也不记查询行。
    qint64 logStart = updateLogSize();
    UpdateProxy none;
    none.mode = UpdateProxy::Mode::None;
    QCOMPARE(socketProxyFor(none, url, lookup).type(), QNetworkProxy::NoProxy);
    for (const UpdateProxy::Type type : {UpdateProxy::Type::Http, UpdateProxy::Type::Socks5}) {
        UpdateProxy custom = customProxy(7890);
        custom.type = type;
        custom.host = QStringLiteral("proxy.lan");
        const QNetworkProxy proxy = socketProxyFor(custom, url, lookup);
        QCOMPARE(proxy.type(),
                 type == UpdateProxy::Type::Socks5 ? QNetworkProxy::Socks5Proxy : QNetworkProxy::HttpProxy);
        QCOMPARE(proxy.hostName(), QStringLiteral("proxy.lan"));
        QCOMPARE(proxy.port(), quint16(7890));
    }
    QVERIFY(queried.isEmpty());
    QString log = updateLogSince(logStart);
    QVERIFY2(!log.contains(systemLookupLine()), qPrintable(log));

    // 使用系统代理：按这个地址查一次，取第一项；HttpCachingProxy 换成同一地址的 HttpProxy，
    // 没有结果或第一项是 DefaultProxy、NoProxy 时直连。每次查询记一行。
    const QNetworkProxy caching(QNetworkProxy::HttpCachingProxy, QStringLiteral("a"), 1, QStringLiteral("user"),
                                QStringLiteral("secret"));
    const QNetworkProxy socks(QNetworkProxy::Socks5Proxy, QStringLiteral("b"), 2);
    struct Row {
        const char *name;
        QList<QNetworkProxy> answer;
        QNetworkProxy::ProxyType type;
        QString host;
        quint16 port;
    };
    const QList<Row> rows{
        {"caching first", {caching, socks}, QNetworkProxy::HttpProxy, QStringLiteral("a"), 1},
        {"socks5", {socks}, QNetworkProxy::Socks5Proxy, QStringLiteral("b"), 2},
        {"empty", {}, QNetworkProxy::NoProxy, QString(), 0},
        {"default", {QNetworkProxy(QNetworkProxy::DefaultProxy)}, QNetworkProxy::NoProxy, QString(), 0},
        {"no proxy first", {QNetworkProxy(QNetworkProxy::NoProxy), socks}, QNetworkProxy::NoProxy, QString(), 0},
    };
    for (const Row &row : rows) {
        answer = row.answer;
        queried.clear();
        logStart = updateLogSize();
        const QNetworkProxy proxy = socketProxyFor(UpdateProxy(), url, lookup);
        QVERIFY2(queried == QList<QUrl>{url}, row.name);
        QVERIFY2(proxy.type() == row.type, row.name);
        QVERIFY2(proxy.hostName() == row.host && proxy.port() == row.port, row.name);
        log = updateLogSince(logStart);
        QVERIFY2(log.count(systemLookupLine()) == 1, qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("proxy %1 -> ").arg(url.toString())), qPrintable(log));
    }
    // 换来的 HttpProxy 是新建的：带着原来的用户名和密码，能当隧道用。
    answer = {caching};
    const QNetworkProxy converted = socketProxyFor(UpdateProxy(), url, lookup);
    QCOMPARE(converted.user(), QStringLiteral("user"));
    QCOMPARE(converted.password(), QStringLiteral("secret"));
    QVERIFY(converted.capabilities() & QNetworkProxy::TunnelingCapability);
}

namespace {

QByteArray randomBytes(qsizetype size, quint32 seed)
{
    QByteArray bytes(size, Qt::Uninitialized);
    QRandomGenerator generator(seed);
    generator.fillRange(reinterpret_cast<quint32 *>(bytes.data()), size / qsizetype(sizeof(quint32)));
    return bytes;
}

QByteArray sha256(const QByteArray &bytes)
{
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
}

// 状态行加若干头部行，以空行结尾。
QByteArray responseHead(const QByteArray &statusLine, const QList<QByteArray> &fields = {})
{
    QByteArray head = statusLine + "\r\n";
    for (const QByteArray &field : fields) head += field + "\r\n";
    return head + "\r\n";
}

// 请求头拆成行（去掉行尾和结尾的空行）：第一项是请求行，其余排好序，比较时不看头部的先后。
QList<QByteArray> requestLines(const QByteArray &head)
{
    QList<QByteArray> lines = head.split('\n');
    for (QByteArray &line : lines) {
        if (line.endsWith('\r')) line.chop(1);
    }
    while (!lines.isEmpty() && lines.last().isEmpty()) lines.removeLast();
    if (lines.size() > 1) std::sort(lines.begin() + 1, lines.end());
    return lines;
}

// 仅测试用的回环服务：每条连接收完请求头就按剧本应答，并记下请求头。第 i 条连接用第 i 个剧本，
// 剧本不够时用最后一个。剧本是若干段字节：逐字节的段每次只写一个字节，上一个字节交给系统后才写下一个，
// 让客户端分很多次收到；写完按 closeAfter 断开或保持连接。
class ScriptedServer final : public QObject
{
public:
    struct Segment {
        QByteArray bytes;
        bool bytewise = false;
    };
    struct Script {
        QList<Segment> segments;
        bool closeAfter = true;
    };

    explicit ScriptedServer(const QHostAddress &address = QHostAddress::LocalHost)
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) serve(socket);
        });
        m_listening = m_server.listen(address, 0);
        m_host = address.protocol() == QAbstractSocket::IPv6Protocol ? QLatin1Char('[') + address.toString() + QLatin1Char(']')
                                                                      : address.toString();
    }

    bool isListening() const { return m_listening; }
    quint16 port() const { return m_server.serverPort(); }
    QUrl url(const QString &path) const { return QUrl(QStringLiteral("http://%1:%2%3").arg(m_host).arg(port()).arg(path)); }
    void setScripts(const QList<Script> &scripts) { m_scripts = scripts; }
    // 不等请求头，收到第一批字节就应答：TLS 握手的第一条消息不是 HTTP 请求。
    void answerFirstBytes() { m_answerFirstBytes = true; }
    int connectionCount() const { return m_connections; }
    int closedCount() const { return m_closed; }
    QList<QByteArray> requestHeads() const { return m_heads; }
    // 往还开着的连接上接着写。
    void sendToOpen(const QByteArray &bytes)
    {
        for (const QPointer<QTcpSocket> &socket : std::as_const(m_open)) {
            if (socket && socket->state() == QAbstractSocket::ConnectedState) socket->write(bytes);
        }
    }

private:
    void serve(QTcpSocket *socket)
    {
        const Script script = m_scripts.isEmpty() ? Script() : m_scripts.at(qMin(m_connections, m_scripts.size() - 1));
        ++m_connections;
        m_open << socket;
        connect(socket, &QTcpSocket::disconnected, socket, [this, socket] {
            ++m_closed;
            socket->deleteLater();
        });
        auto pending = std::make_shared<QByteArray>();
        auto answered = std::make_shared<bool>(false);
        connect(socket, &QTcpSocket::readyRead, socket, [this, socket, script, pending, answered] {
            *pending += socket->readAll();
            if (*answered) return;
            const qsizetype end = pending->indexOf("\r\n\r\n");
            if (end < 0 && !m_answerFirstBytes) return;
            *answered = true;
            m_heads << (end < 0 ? *pending : pending->left(end + 4));
            play(socket, script);
        });
    }

    static void play(QTcpSocket *socket, const Script &script)
    {
        auto writes = std::make_shared<QList<QByteArray>>();
        for (const Segment &segment : script.segments) {
            if (!segment.bytewise) {
                if (!segment.bytes.isEmpty()) *writes << segment.bytes;
                continue;
            }
            for (const char byte : segment.bytes) *writes << QByteArray(1, byte);
        }
        const bool closeAfter = script.closeAfter;
        const auto next = [socket, writes, closeAfter] {
            if (socket->bytesToWrite() > 0) return;
            if (!writes->isEmpty()) socket->write(writes->takeFirst());
            else if (closeAfter) socket->disconnectFromHost();
        };
        connect(socket, &QTcpSocket::bytesWritten, socket, next);
        next();
    }

    QList<Script> m_scripts;
    QList<QPointer<QTcpSocket>> m_open;
    QList<QByteArray> m_heads;
    QString m_host;
    int m_connections = 0;
    int m_closed = 0;
    bool m_answerFirstBytes = false;
    bool m_listening = false;
    QTcpServer m_server; // 放最后、最先销毁：连接随它关闭时，上面记录用的字段都还在
};

ScriptedServer::Script reply(const QByteArray &bytes, bool closeAfter = true)
{
    ScriptedServer::Script script;
    script.segments.append({bytes, false});
    script.closeAfter = closeAfter;
    return script;
}

// 把 body 编成分块传输，块长依次取 sizes 循环。单数号块的块头用大写十六进制并带扩展；
// 前 4 块的块头和块尾 CRLF、结尾的空块和尾部头都逐字节写出，块头要分多次才收得全。
QList<ScriptedServer::Segment> chunkedSegments(const QByteArray &body)
{
    const QList<qsizetype> sizes{1, 8000, 65543, 100000};
    QList<ScriptedServer::Segment> segments;
    qsizetype pos = 0;
    for (int index = 0; pos < body.size(); ++index) {
        const qsizetype size = qMin(sizes.at(index % sizes.size()), body.size() - pos);
        QByteArray header = QByteArray::number(size, 16);
        if (index % 2) header = header.toUpper() + ";name=value";
        const bool split = index < 4;
        segments.append({header + "\r\n", split});
        segments.append({body.mid(pos, size), false});
        segments.append({"\r\n", split});
        pos += size;
    }
    segments.append({"0\r\nX-Trailer: yes\r\n\r\n", true});
    return segments;
}

// 记下一次下载发出的全部信号：成功记 "ok"，失败记 "error: <文字>"。
// 连接挂在 context 上，记录对象先销毁时不会再被调用。
struct DownloadRecorder {
    QByteArray body;
    QList<qsizetype> chunkSizes;
    QStringList started; // "<状态码> <rangeStart> <totalSize>"
    QList<QUrl> redirects;
    QStringList finishes;
    QObject context;

    explicit DownloadRecorder(PackageDownload *download)
    {
        QObject::connect(download, &PackageDownload::bodyReceived, &context, [this](const QByteArray &chunk) {
            body += chunk;
            chunkSizes << chunk.size();
        });
        QObject::connect(download, &PackageDownload::responseStarted, &context,
                         [this](int status, qint64 rangeStart, qint64 totalSize) {
                             started << QStringLiteral("%1 %2 %3").arg(status).arg(rangeStart).arg(totalSize);
                         });
        QObject::connect(download, &PackageDownload::redirected, &context,
                         [this](const QUrl &url) { redirects << url; });
        QObject::connect(download, &PackageDownload::finished, &context, [this](bool ok, const QString &error) {
            finishes << (ok && error.isEmpty() ? QStringLiteral("ok")
                                               : (ok ? QStringLiteral("ok: ") : QStringLiteral("error: ")) + error);
        });
    }

    bool done() const { return !finishes.isEmpty(); }
    // 正文的前 bytes 字节分几次交出。
    int piecesCovering(qsizetype bytes) const
    {
        int pieces = 0;
        for (qsizetype covered = 0; covered < bytes && pieces < chunkSizes.size(); ++pieces)
            covered += chunkSizes.at(pieces);
        return pieces;
    }
    bool failedWithText() const
    {
        return finishes.size() == 1 && finishes.first().startsWith(QLatin1String("error: "))
            && finishes.first().size() > 7;
    }
};

PackageDownload::Request loopbackRequest(const QUrl &url)
{
    PackageDownload::Request request;
    request.url = url;
    request.userAgent = QByteArrayLiteral("QQCom-plus-test/1.0");
    request.proxyFor = [](const QUrl &) { return QNetworkProxy(QNetworkProxy::NoProxy); };
    request.urlAllowed = [](const QUrl &) { return true; };
    return request;
}

// 仅测试用的回环 HTTP 代理：只认 CONNECT，记下每个请求头，回 200 后转接到 127.0.0.1:<targetPort>
// （不管 CONNECT 写的是哪个地址）。200 的应答头分两次写，第二段和目标已经发来的数据一起写，
// 客户端得按应答头结尾切分。
class FakeConnectProxy final : public QObject
{
public:
    explicit FakeConnectProxy(quint16 targetPort) : m_targetPort(targetPort)
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) serve(socket);
        });
        m_listening = m_server.listen(QHostAddress::LocalHost, 0);
    }

    bool isListening() const { return m_listening; }
    quint16 port() const { return m_server.serverPort(); }
    QList<QByteArray> requestLines() const
    {
        QList<QByteArray> lines;
        for (const QByteArray &request : m_requests) lines << request.left(request.indexOf("\r\n"));
        return lines;
    }

private:
    void serve(QTcpSocket *client)
    {
        connect(client, &QTcpSocket::disconnected, client, &QObject::deleteLater);
        connect(client, &QTcpSocket::readyRead, client, [this, client] {
            if (client->property("answered").toBool()) return; // 转接以后由 tunnel() 里的连接搬数据
            const QByteArray head = client->property("head").toByteArray() + client->readAll();
            const qsizetype end = head.indexOf("\r\n\r\n");
            if (end < 0) {
                client->setProperty("head", head);
                return;
            }
            client->setProperty("answered", true);
            m_requests << head.left(end + 4);
            tunnel(client, head.mid(end + 4));
        });
    }

    void tunnel(QTcpSocket *client, const QByteArray &early)
    {
        auto *target = new QTcpSocket(client);
        target->setProxy(QNetworkProxy::NoProxy);
        const auto piping = [client] { return client->property("piping").toBool(); };
        connect(target, &QTcpSocket::connected, client, [client, target, early] {
            client->write("HTTP/1.1 200 Conn");
            QTimer::singleShot(20, client, [client, target, early] {
                client->write("ection established\r\nProxy-Agent: fake\r\n\r\n" + target->readAll());
                client->setProperty("piping", true);
                const QByteArray pending = early + client->readAll();
                if (target->state() != QAbstractSocket::ConnectedState) {
                    client->disconnectFromHost();
                    return;
                }
                if (!pending.isEmpty()) target->write(pending);
            });
        });
        connect(client, &QTcpSocket::readyRead, target, [client, target, piping] {
            if (piping() && target->state() == QAbstractSocket::ConnectedState) target->write(client->readAll());
        });
        connect(target, &QTcpSocket::readyRead, client, [client, target, piping] {
            if (piping()) client->write(target->readAll());
        });
        connect(target, &QTcpSocket::disconnected, client, [client, target, piping] {
            if (!piping()) return; // 应答头还没写完，留给上面的定时器收尾
            client->write(target->readAll());
            client->disconnectFromHost();
        });
        target->connectToHost(QHostAddress::LocalHost, m_targetPort);
    }

    quint16 m_targetPort;
    bool m_listening = false;
    QList<QByteArray> m_requests;
    QTcpServer m_server; // 放最后、最先销毁，见 ScriptedServer
};

// 仅测试用的回环 SOCKS5 代理：只认「无认证」和 CONNECT，按请求里的地址连目标后双向转接，
// 记下每个 CONNECT 的目标 "<地址>:<端口>"。
class FakeSocks5Proxy final : public QObject
{
public:
    FakeSocks5Proxy()
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) serve(socket);
        });
        m_listening = m_server.listen(QHostAddress::LocalHost, 0);
    }

    bool isListening() const { return m_listening; }
    quint16 port() const { return m_server.serverPort(); }
    QStringList targets() const { return m_targets; }

private:
    enum class Stage { Greeting, Request, Connecting, Piping };
    struct Session {
        QByteArray pending;
        Stage stage = Stage::Greeting;
    };

    void serve(QTcpSocket *client)
    {
        auto session = std::make_shared<Session>();
        auto *target = new QTcpSocket(client);
        target->setProxy(QNetworkProxy::NoProxy);
        connect(client, &QTcpSocket::disconnected, client, &QObject::deleteLater);
        connect(client, &QTcpSocket::readyRead, client, [this, client, target, session] {
            session->pending += client->readAll();
            const QByteArray &in = session->pending;
            if (session->stage == Stage::Piping) {
                target->write(std::exchange(session->pending, {}));
                return;
            }
            if (session->stage == Stage::Greeting) {
                if (in.size() < 2 || in.size() < 2 + quint8(in.at(1))) return;
                if (in.at(0) != 5 || !in.mid(2, quint8(in.at(1))).contains('\0')) {
                    client->abort();
                    return;
                }
                session->pending.remove(0, 2 + quint8(in.at(1)));
                client->write(QByteArray::fromHex("0500"));
                session->stage = Stage::Request;
            }
            if (session->stage != Stage::Request || in.size() < 5) return;
            if (in.at(0) != 5 || in.at(1) != 1 || (in.at(3) != 1 && in.at(3) != 3)) {
                client->abort();
                return;
            }
            const qsizetype portAt = in.at(3) == 1 ? 8 : 5 + quint8(in.at(4));
            if (in.size() < portAt + 2) return;
            const QString host = in.at(3) == 1 ? QHostAddress(qFromBigEndian<quint32>(in.constData() + 4)).toString()
                                               : QString::fromLatin1(in.mid(5, quint8(in.at(4))));
            const quint16 port = qFromBigEndian<quint16>(in.constData() + portAt);
            session->pending.remove(0, portAt + 2);
            session->stage = Stage::Connecting;
            m_targets << QStringLiteral("%1:%2").arg(host).arg(port);
            target->connectToHost(host, port);
        });
        connect(target, &QTcpSocket::connected, client, [client, target, session] {
            client->write(QByteArray::fromHex("05000001000000000000"));
            session->stage = Stage::Piping;
            if (!session->pending.isEmpty()) target->write(std::exchange(session->pending, {}));
        });
        connect(target, &QTcpSocket::errorOccurred, client, [client, session] {
            if (session->stage != Stage::Connecting) return;
            client->write(QByteArray::fromHex("05050001000000000000")); // 目标拒绝连接
            client->disconnectFromHost();
        });
        connect(target, &QTcpSocket::readyRead, client, [client, target] { client->write(target->readAll()); });
        connect(target, &QTcpSocket::disconnected, client, [client, target] {
            client->write(target->readAll());
            client->disconnectFromHost();
        });
    }

    bool m_listening = false;
    QStringList m_targets;
    QTcpServer m_server; // 放最后、最先销毁，见 ScriptedServer
};

} // namespace

void UpdateManifestTest::packageDownloadFetchesBody()
{
    const QByteArray body = randomBytes(1024 * 1024, 20261127);
    const QByteArray head = responseHead("HTTP/1.1 200 OK", {"Content-Length: 1048576", "Connection: close"});
    // 一次整块写出；一次把应答头和正文开头逐字节写出，客户端分很多次收到。两次写完都不断开：收够长度就该结束。
    for (const bool bytewise : {false, true}) {
        ScriptedServer server;
        QVERIFY(server.isListening());
        ScriptedServer::Script script;
        script.segments = {{head, bytewise}, {body.left(64), bytewise}, {body.mid(64), false}};
        script.closeAfter = false;
        server.setScripts({script});
        const QUrl url = server.url(QStringLiteral("/p.zip"));
        PackageDownload download;
        DownloadRecorder record(&download);
        QCOMPARE(download.httpStatus(), 0);
        download.start(loopbackRequest(url));
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        QCOMPARE(record.finishes, QStringList{QStringLiteral("ok")});
        QCOMPARE(record.started, QStringList{QStringLiteral("200 0 1048576")});
        QCOMPARE(record.body.size(), body.size());
        QVERIFY(record.body == body);
        // 逐字节写出时，正文开头的 64 字节确实分了很多次才到（应答头在它们之前，同样是逐字节到的）。
        if (bytewise) QVERIFY2(record.piecesCovering(64) > 8, qPrintable(QString::number(record.piecesCovering(64))));
        QCOMPARE(download.httpStatus(), 200);
        QCOMPARE(download.url(), url);
        QCOMPARE(server.requestHeads().size(), 1);
        const QByteArray expected = "GET /p.zip HTTP/1.1\r\nHost: 127.0.0.1:" + QByteArray::number(server.port())
                                    + "\r\nUser-Agent: QQCom-plus-test/1.0\r\nAccept: */*\r\n"
                                      "Accept-Encoding: identity\r\nConnection: close\r\n\r\n";
        QCOMPARE(requestLines(server.requestHeads().first()), requestLines(expected));
        // 收完就断开，不等服务器先关。
        QTRY_COMPARE_WITH_TIMEOUT(server.closedCount(), 1, 10000);
        QCOMPARE(record.finishes.size(), 1);
    }

    // 续传：请求带 Range。
    ScriptedServer server;
    QVERIFY(server.isListening());
    server.setScripts({reply(responseHead("HTTP/1.1 206 Partial Content",
                                          {"Content-Range: bytes 4096-1048575/1048576", "Content-Length: 1044480"})
                             + body.mid(4096))});
    PackageDownload download;
    DownloadRecorder record(&download);
    PackageDownload::Request request = loopbackRequest(server.url(QStringLiteral("/p.zip")));
    request.resumeFrom = 4096;
    download.start(request);
    QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
    QCOMPARE(record.finishes, QStringList{QStringLiteral("ok")});
    QVERIFY(record.body == body.mid(4096));
    QCOMPARE(server.requestHeads().size(), 1);
    QVERIFY2(requestLines(server.requestHeads().first()).contains("Range: bytes=4096-"),
             server.requestHeads().first().constData());

    // IPv6 回环：Host 头里的地址带方括号。
    ScriptedServer v6(QHostAddress::LocalHostIPv6);
    QVERIFY(v6.isListening());
    v6.setScripts({reply(responseHead("HTTP/1.1 200 OK", {"Content-Length: 1"}) + "x")});
    const QUrl v6Url = v6.url(QStringLiteral("/p.zip"));
    QCOMPARE(v6Url.host(), QStringLiteral("::1"));
    PackageDownload v6Download;
    DownloadRecorder v6Record(&v6Download);
    v6Download.start(loopbackRequest(v6Url));
    QTRY_VERIFY_WITH_TIMEOUT(v6Record.done(), 10000);
    QCOMPARE(v6Record.finishes, QStringList{QStringLiteral("ok")});
    QCOMPARE(v6.requestHeads().size(), 1);
    QVERIFY2(requestLines(v6.requestHeads().first()).contains("Host: [::1]:" + QByteArray::number(v6.port())),
             v6.requestHeads().first().constData());
}

void UpdateManifestTest::bodyFramingVariants()
{
    const QByteArray body = randomBytes(1024 * 1024, 7);

    // 分块传输：块头分多次到达、带扩展，结尾是空块和尾部头。写完不断开：收到空块和尾部头就该结束。
    {
        ScriptedServer server;
        QVERIFY(server.isListening());
        ScriptedServer::Script script;
        script.segments << ScriptedServer::Segment{
            responseHead("HTTP/1.1 200 OK", {"Transfer-Encoding: chunked", "Connection: close"}), true};
        script.segments << chunkedSegments(body);
        script.closeAfter = false;
        server.setScripts({script});
        PackageDownload download;
        DownloadRecorder record(&download);
        download.start(loopbackRequest(server.url(QStringLiteral("/p.zip"))));
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        QCOMPARE(record.finishes, QStringList{QStringLiteral("ok")});
        QCOMPARE(record.started, QStringList{QStringLiteral("200 0 -1")});
        QCOMPARE(record.body.size(), body.size());
        QVERIFY(record.body == body);
        QTRY_COMPARE_WITH_TIMEOUT(server.closedCount(), 1, 10000);
    }

    // Transfer-Encoding: chunked 与 Content-Length 同时出现：按分块收，不看 Content-Length。
    {
        ScriptedServer server;
        QVERIFY(server.isListening());
        ScriptedServer::Script script;
        script.segments << ScriptedServer::Segment{
            responseHead("HTTP/1.1 200 OK", {"Content-Length: 5", "Transfer-Encoding: chunked"}), false};
        script.segments << chunkedSegments(body.left(200000));
        script.closeAfter = false;
        server.setScripts({script});
        PackageDownload download;
        DownloadRecorder record(&download);
        download.start(loopbackRequest(server.url(QStringLiteral("/p.zip"))));
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        QCOMPARE(record.finishes, QStringList{QStringLiteral("ok")});
        QCOMPARE(record.started, QStringList{QStringLiteral("200 0 -1")});
        QCOMPARE(record.body.size(), qsizetype(200000));
        QVERIFY(record.body == body.left(200000));
    }

    // 不给长度：收到对方断开为止。
    {
        ScriptedServer server;
        QVERIFY(server.isListening());
        server.setScripts({reply(responseHead("HTTP/1.1 200 OK", {"Connection: close"}) + body)});
        PackageDownload download;
        DownloadRecorder record(&download);
        download.start(loopbackRequest(server.url(QStringLiteral("/p.zip"))));
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        QCOMPARE(record.finishes, QStringList{QStringLiteral("ok")});
        QCOMPARE(record.started, QStringList{QStringLiteral("200 0 -1")});
        QVERIFY(record.body == body);
    }

    // 206：起点和总长取自 Content-Range。
    {
        ScriptedServer server;
        QVERIFY(server.isListening());
        server.setScripts({reply(responseHead("HTTP/1.1 206 Partial Content",
                                              {"Content-Range: bytes 4096-1048575/1048576", "Content-Length: 1044480"})
                                 + body.mid(4096))});
        PackageDownload download;
        DownloadRecorder record(&download);
        PackageDownload::Request request = loopbackRequest(server.url(QStringLiteral("/p.zip")));
        request.resumeFrom = 4096;
        download.start(request);
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        QCOMPARE(record.finishes, QStringList{QStringLiteral("ok")});
        QCOMPARE(record.started, QStringList{QStringLiteral("206 4096 1048576")});
        QCOMPARE(download.httpStatus(), 206);
        QVERIFY(record.body == body.mid(4096));
    }

    // HTTP/1.0 状态行；超出 Content-Length 的字节不算正文。
    {
        ScriptedServer server;
        QVERIFY(server.isListening());
        server.setScripts(
            {reply(responseHead("HTTP/1.0 200 OK", {"Content-Length: 1000"}) + body.left(1000) + "TRAILING GARBAGE",
                   false)});
        PackageDownload download;
        DownloadRecorder record(&download);
        download.start(loopbackRequest(server.url(QStringLiteral("/p.zip"))));
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        QCOMPARE(record.finishes, QStringList{QStringLiteral("ok")});
        QCOMPARE(record.started, QStringList{QStringLiteral("200 0 1000")});
        QCOMPARE(record.body, body.left(1000));
    }
}

void UpdateManifestTest::prematureCloseIsAnError()
{
    const QByteArray body = randomBytes(300 * 1024, 11);

    // 声明 1 MB、只发 300 KB 就断开：失败，已收到的正文恰好是那 300 KB。
    {
        ScriptedServer server;
        QVERIFY(server.isListening());
        server.setScripts({reply(responseHead("HTTP/1.1 200 OK", {"Content-Length: 1048576"}) + body)});
        PackageDownload download;
        DownloadRecorder record(&download);
        download.start(loopbackRequest(server.url(QStringLiteral("/p.zip"))));
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        QCOMPARE(record.finishes,
                 QStringList{QStringLiteral("error: connection closed before the body was complete")});
        QCOMPARE(record.started, QStringList{QStringLiteral("200 0 1048576")});
        QCOMPARE(record.body.size(), body.size());
        QVERIFY(record.body == body);
    }

    // 分块传输在一块的中间断开。
    {
        ScriptedServer server;
        QVERIFY(server.isListening());
        server.setScripts({reply(responseHead("HTTP/1.1 200 OK", {"Transfer-Encoding: chunked"}) + "10000\r\n"
                                 + body.left(1000))});
        PackageDownload download;
        DownloadRecorder record(&download);
        download.start(loopbackRequest(server.url(QStringLiteral("/p.zip"))));
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        QCOMPARE(record.finishes,
                 QStringList{QStringLiteral("error: connection closed before the body was complete")});
        QCOMPARE(record.body, body.left(1000));
    }

    // 分块传输在两块之间断开（还没收到结尾的空块）。
    {
        ScriptedServer server;
        QVERIFY(server.isListening());
        server.setScripts({reply(responseHead("HTTP/1.1 200 OK", {"Transfer-Encoding: chunked"}) + "3e8\r\n"
                                 + body.left(1000) + "\r\n")});
        PackageDownload download;
        DownloadRecorder record(&download);
        download.start(loopbackRequest(server.url(QStringLiteral("/p.zip"))));
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        QVERIFY2(record.failedWithText(), qPrintable(record.finishes.join(QLatin1Char('|'))));
        QCOMPARE(record.body, body.left(1000));
    }

    // 应答头没发完就断开：失败，没有 responseStarted。
    {
        ScriptedServer server;
        QVERIFY(server.isListening());
        server.setScripts({reply("HTTP/1.1 200 OK\r\nContent-Len")});
        PackageDownload download;
        DownloadRecorder record(&download);
        download.start(loopbackRequest(server.url(QStringLiteral("/p.zip"))));
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        QVERIFY2(record.failedWithText(), qPrintable(record.finishes.join(QLatin1Char('|'))));
        QVERIFY(record.started.isEmpty());
        QVERIFY(record.chunkSizes.isEmpty());
        QCOMPARE(download.httpStatus(), 0);
    }
}

void UpdateManifestTest::redirectsAreFollowedSafely()
{
    const QByteArray body = randomBytes(64 * 1024, 5);
    const QByteArray partial = responseHead("HTTP/1.1 206 Partial Content",
                                            {"Content-Range: bytes 4096-65535/65536", "Content-Length: 61440"})
                               + body.mid(4096);
    const auto redirectTo = [](const QByteArray &location, const QByteArray &status = "HTTP/1.1 302 Found") {
        // 跳转应答之后不断开：不必等服务器关就去连新地址。
        return reply(responseHead(status, {"Location: " + location, "Content-Length: 0"}), false);
    };

    // 跳到另一个回环服务：Location 用绝对地址和省略协议的相对地址；Range 头随跳转保留，每条连接问一次代理。
    struct Row {
        const char *name;
        QByteArray location; // {B} 换成第二个服务的端口
        QByteArray status;
    };
    for (const Row &row : {Row{"absolute", "http://127.0.0.1:{B}/b/p.zip", "HTTP/1.1 302 Found"},
                           Row{"network-path", "//127.0.0.1:{B}/b/p.zip", "HTTP/1.1 307 Temporary Redirect"}}) {
        ScriptedServer first;
        ScriptedServer second;
        QVERIFY(first.isListening() && second.isListening());
        first.setScripts({redirectTo(QByteArray(row.location).replace("{B}", QByteArray::number(second.port())),
                                     row.status)});
        second.setScripts({reply(partial)});
        const QUrl start = first.url(QStringLiteral("/a/p.zip"));
        const QUrl target = second.url(QStringLiteral("/b/p.zip"));
        QList<QUrl> proxyQueries;
        PackageDownload download;
        DownloadRecorder record(&download);
        PackageDownload::Request request = loopbackRequest(start);
        request.resumeFrom = 4096;
        request.proxyFor = [&proxyQueries](const QUrl &url) {
            proxyQueries << url;
            return QNetworkProxy(QNetworkProxy::NoProxy);
        };
        download.start(request);
        QTRY_VERIFY2_WITH_TIMEOUT(record.done(), row.name, 10000);
        QVERIFY2(record.finishes == QStringList{QStringLiteral("ok")}, row.name);
        QCOMPARE(record.redirects, QList<QUrl>{target});
        QCOMPARE(record.started, QStringList{QStringLiteral("206 4096 65536")});
        QVERIFY2(record.body == body.mid(4096), row.name);
        QCOMPARE(download.url(), target);
        QCOMPARE(proxyQueries, (QList<QUrl>{start, target}));
        QCOMPARE(first.connectionCount(), 1);
        QCOMPARE(second.connectionCount(), 1);
        const QList<QByteArray> lines = requestLines(second.requestHeads().value(0));
        QCOMPARE(lines.value(0), QByteArray("GET /b/p.zip HTTP/1.1"));
        QVERIFY2(lines.contains("Range: bytes=4096-"), second.requestHeads().value(0).constData());
        QVERIFY2(lines.contains("Host: 127.0.0.1:" + QByteArray::number(second.port())),
                 second.requestHeads().value(0).constData());
    }

    // 相对路径按当前地址解析。
    {
        ScriptedServer server;
        QVERIFY(server.isListening());
        server.setScripts({redirectTo("../b/p.zip?v=1", "HTTP/1.1 301 Moved Permanently"), reply(partial)});
        PackageDownload download;
        DownloadRecorder record(&download);
        PackageDownload::Request request = loopbackRequest(server.url(QStringLiteral("/a/x/p.zip")));
        request.resumeFrom = 4096;
        download.start(request);
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        QCOMPARE(record.finishes, QStringList{QStringLiteral("ok")});
        QCOMPARE(download.url(), server.url(QStringLiteral("/a/b/p.zip?v=1")));
        QCOMPARE(requestLines(server.requestHeads().value(1)).value(0), QByteArray("GET /a/b/p.zip?v=1 HTTP/1.1"));
        QVERIFY(record.body == body.mid(4096));
    }

    // 跳转目标不被允许：直接失败，目标一次都没被连接。
    {
        ScriptedServer first;
        ScriptedServer second;
        QVERIFY(first.isListening() && second.isListening());
        first.setScripts({redirectTo(second.url(QStringLiteral("/b/p.zip")).toEncoded())});
        second.setScripts({reply(partial)});
        const QUrl start = first.url(QStringLiteral("/a/p.zip"));
        PackageDownload download;
        DownloadRecorder record(&download);
        PackageDownload::Request request = loopbackRequest(start);
        request.urlAllowed = [start](const QUrl &url) { return url == start; };
        download.start(request);
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        QCOMPARE(record.finishes, QStringList{QStringLiteral("error: redirect to a disallowed URL")});
        QVERIFY(record.redirects.isEmpty());
        QVERIFY(record.started.isEmpty());
        QCOMPARE(download.url(), start);
        QCOMPARE(download.httpStatus(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(first.closedCount(), 1, 10000);
        QCOMPARE(second.connectionCount(), 0);
    }

    // 最多跟 5 次：5 次之后拿到正文；第 6 次跳转按失败结束。
    for (const int hops : {5, 6}) {
        ScriptedServer server;
        QVERIFY(server.isListening());
        QList<ScriptedServer::Script> scripts;
        for (int i = 0; i < hops; ++i) scripts << redirectTo("/r" + QByteArray::number(i + 1));
        scripts << reply(partial);
        server.setScripts(scripts);
        PackageDownload download;
        DownloadRecorder record(&download);
        PackageDownload::Request request = loopbackRequest(server.url(QStringLiteral("/r0")));
        request.resumeFrom = 4096;
        download.start(request);
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        if (hops == 5) {
            QCOMPARE(record.finishes, QStringList{QStringLiteral("ok")});
            QCOMPARE(server.connectionCount(), 6);
            QCOMPARE(download.url(), server.url(QStringLiteral("/r5")));
        } else {
            QCOMPARE(record.finishes, QStringList{QStringLiteral("error: too many redirects")});
            QCOMPARE(server.connectionCount(), 6);
            QVERIFY(record.started.isEmpty());
        }
        QCOMPARE(record.redirects.size(), 5);
    }

    // 起始地址不被允许：不问代理、不发起连接。
    {
        ScriptedServer server;
        QVERIFY(server.isListening());
        server.setScripts({reply(partial)});
        int proxyQueries = 0;
        PackageDownload download;
        DownloadRecorder record(&download);
        PackageDownload::Request request = loopbackRequest(server.url(QStringLiteral("/p.zip")));
        request.urlAllowed = [](const QUrl &) { return false; };
        request.proxyFor = [&proxyQueries](const QUrl &) {
            ++proxyQueries;
            return QNetworkProxy(QNetworkProxy::NoProxy);
        };
        download.start(request);
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        QVERIFY2(record.failedWithText(), qPrintable(record.finishes.join(QLatin1Char('|'))));
        QCOMPARE(proxyQueries, 0);
        QCOMPARE(server.connectionCount(), 0);
    }

    // https 不得跳到 http；目标还要通过 urlAllowed。
    const auto always = [](const QUrl &) { return true; };
    const auto never = [](const QUrl &) { return false; };
    QVERIFY(!redirectAllowed(QUrl(QStringLiteral("https://a/x")), QUrl(QStringLiteral("http://127.0.0.1:1/y")), always));
    QVERIFY(redirectAllowed(QUrl(QStringLiteral("https://a/x")), QUrl(QStringLiteral("https://b/y")), always));
    QVERIFY(redirectAllowed(QUrl(QStringLiteral("http://127.0.0.1:1/x")), QUrl(QStringLiteral("https://b/y")), always));
    QVERIFY(!redirectAllowed(QUrl(QStringLiteral("https://a/x")), QUrl(QStringLiteral("https://b/y")), never));
    QVERIFY(!redirectAllowed(QUrl(QStringLiteral("https://a/x")), QUrl(QStringLiteral("https://b/y")), {}));
}

void UpdateManifestTest::statusAndHeaderErrors()
{
    // 不是 200/206 的最终应答：不交正文，按失败结束，状态码照实给出。跳转状态码没有 Location、Location 为空
    // 或指回当前地址（片段不算）时也是最终应答，不再连同一个地址。{SELF} 换成当前地址。
    struct StatusRow {
        int status;
        QByteArray location; // 空：不发 Location 头
    };
    for (const StatusRow &row : {StatusRow{404, {}}, StatusRow{416, {}}, StatusRow{500, {}}, StatusRow{302, {}},
                                 StatusRow{302, "Location: "}, StatusRow{301, "Location: {SELF}"},
                                 StatusRow{307, "Location: p.zip"}, StatusRow{308, "Location: /p.zip#part"}}) {
        ScriptedServer server;
        QVERIFY(server.isListening());
        const QUrl url = server.url(QStringLiteral("/p.zip"));
        QList<QByteArray> fields{"Content-Length: 9", "Content-Range: bytes */1048576"};
        if (!row.location.isEmpty()) fields << QByteArray(row.location).replace("{SELF}", url.toEncoded());
        server.setScripts({reply(responseHead("HTTP/1.1 " + QByteArray::number(row.status) + " X", fields)
                                 + "not found")});
        PackageDownload download;
        DownloadRecorder record(&download);
        download.start(loopbackRequest(url));
        const QByteArray name = QByteArray::number(row.status) + ' ' + row.location;
        QTRY_VERIFY2_WITH_TIMEOUT(record.done(), name.constData(), 10000);
        QVERIFY2(record.finishes == QStringList{QStringLiteral("error: unexpected HTTP status")},
                 qPrintable(QString::fromLatin1(name) + QLatin1Char(' ') + record.finishes.join(QLatin1Char('|'))));
        QVERIFY(record.chunkSizes.isEmpty());
        QCOMPARE(record.started, QStringList{QStringLiteral("%1 -1 -1").arg(row.status)});
        QCOMPARE(download.httpStatus(), row.status);
        QVERIFY(record.redirects.isEmpty());
        QCOMPARE(server.connectionCount(), 1);
    }

    // 应答头超过 64 KB 还没结束（连接保持）：不等对方，直接失败。
    {
        QByteArray endless = "HTTP/1.1 200 OK\r\n";
        while (endless.size() <= 80 * 1024) endless += "X-Padding: 0123456789abcdef0123456789abcdef\r\n";
        ScriptedServer server;
        QVERIFY(server.isListening());
        server.setScripts({reply(endless, false)});
        PackageDownload download;
        DownloadRecorder record(&download);
        download.start(loopbackRequest(server.url(QStringLiteral("/p.zip"))));
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        QCOMPARE(record.finishes, QStringList{QStringLiteral("error: response headers too large")});
        QVERIFY(record.started.isEmpty());
        QCOMPARE(download.httpStatus(), 0);
    }

    // 不是 HTTP 的应答、不合格的状态行和头部、1xx、坏的块头、过长的数字与行：应答有误；
    // 分块编码的尾部头超过 64 KB 由应答头的上限拦下。连接都保持，不能靠对方断开来结束。
    const QByteArray chunked = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n";
    QByteArray longTrailer = chunked + "1\r\nx\r\n0\r\n";
    while (longTrailer.size() <= 80 * 1024) longTrailer += "X-Trailer-Padding: 0123456789abcdef0123456789\r\n";
    const QString malformedText = QStringLiteral("error: malformed response");
    struct MalformedRow {
        const char *name;
        QByteArray response;
        QString finish;
    };
    const QList<MalformedRow> malformed{
        {"other protocol", "SSH-2.0-OpenSSH_9.6\r\n", malformedText},
        {"status not a number", "HTTP/1.1 2x0 OK\r\n\r\n", malformedText},
        {"unknown version", "HTTP/2 200\r\n\r\n", malformedText},
        {"informational", "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\nx", malformedText},
        {"header without colon", "HTTP/1.1 200 OK\r\nContent-Length 1\r\n\r\nx", malformedText},
        {"space before colon", "HTTP/1.1 200 OK\r\nContent-Length : 1\r\n\r\nx", malformedText},
        {"folded header line", "HTTP/1.1 200 OK\r\nX-Note: a\r\n folded: b\r\nContent-Length: 1\r\n\r\nx", malformedText},
        {"conflicting lengths", "HTTP/1.1 200 OK\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\nxx", malformedText},
        {"negative length", "HTTP/1.1 200 OK\r\nContent-Length: -1\r\n\r\nx", malformedText},
        {"19-digit length", "HTTP/1.1 200 OK\r\nContent-Length: 9999999999999999999\r\n\r\nx", malformedText},
        {"gzip transfer coding", "HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip, chunked\r\n\r\n1\r\nx\r\n0\r\n\r\n",
         malformedText},
        {"bad chunk size", chunked + "zz\r\nx", malformedText},
        {"16-digit chunk size", chunked + "1000000000000000\r\nx", malformedText},
        {"chunk size line over 4 KB", chunked + "1;" + QByteArray(5000, 'a'), malformedText},
        {"missing chunk end", chunked + "1\r\nxy\r\n0\r\n\r\n", malformedText},
        {"trailer over 64 KB", longTrailer, QStringLiteral("error: response headers too large")},
    };
    for (const MalformedRow &row : malformed) {
        ScriptedServer server;
        QVERIFY(server.isListening());
        server.setScripts({reply(row.response, false)});
        PackageDownload download;
        DownloadRecorder record(&download);
        download.start(loopbackRequest(server.url(QStringLiteral("/p.zip"))));
        QTRY_VERIFY2_WITH_TIMEOUT(record.done(), row.name, 10000);
        QVERIFY2(record.finishes == QStringList{row.finish},
                 qPrintable(QString::fromLatin1(row.name) + QLatin1Char(' ') + record.finishes.join(QLatin1Char('|'))));
        if (record.started.isEmpty()) QVERIFY2(record.chunkSizes.isEmpty(), row.name);
    }

    // https 连到明文服务：握手必然失败。服务收到握手消息就回一段 HTTP 文本、连接保持。
    {
        ScriptedServer plain;
        QVERIFY(plain.isListening());
        plain.answerFirstBytes();
        plain.setScripts({reply(responseHead("HTTP/1.1 400 Bad Request", {"Content-Length: 0"}), false)});
        PackageDownload download;
        DownloadRecorder record(&download);
        const QUrl url(QStringLiteral("https://127.0.0.1:%1/p.zip").arg(plain.port()));
        download.start(loopbackRequest(url));
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 5000);
        QVERIFY2(record.failedWithText(), qPrintable(record.finishes.join(QLatin1Char('|'))));
        QVERIFY(record.chunkSizes.isEmpty());
        QVERIFY(record.started.isEmpty());
        QCOMPARE(plain.connectionCount(), 1);
    }
}

void UpdateManifestTest::abortStopsEverything()
{
    const QByteArray body = randomBytes(1024 * 1024, 3);
    const QByteArray head = responseHead("HTTP/1.1 200 OK", {"Content-Length: 1048576"});
    const qsizetype half = body.size() / 2;

    // 正文收到一半时 abort()：恰好一次 finished(false, "aborted")，服务器接着发也不再交正文。
    // 一次由调用方直接调用，一次在 bodyReceived 的槽里调用。
    for (const bool fromSlot : {false, true}) {
        ScriptedServer server;
        QVERIFY(server.isListening());
        server.setScripts({reply(head + body.left(half), false)});
        PackageDownload download;
        DownloadRecorder record(&download);
        qsizetype receivedAtAbort = -1;
        if (fromSlot) {
            connect(&download, &PackageDownload::bodyReceived, &record.context, [&] {
                if (receivedAtAbort < 0 && record.body.size() >= half / 2) {
                    receivedAtAbort = record.body.size();
                    download.abort();
                }
            });
        }
        download.start(loopbackRequest(server.url(QStringLiteral("/p.zip"))));
        if (fromSlot) {
            QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        } else {
            QTRY_COMPARE_WITH_TIMEOUT(record.body.size(), half, 10000);
            receivedAtAbort = record.body.size();
            QVERIFY(!record.done());
            download.abort();
        }
        QCOMPARE(record.finishes, QStringList{QStringLiteral("error: aborted")});
        server.sendToOpen(body.mid(half));
        QTRY_COMPARE_WITH_TIMEOUT(server.closedCount(), 1, 10000);
        QCOMPARE(record.body.size(), receivedAtAbort);
        QCOMPARE(record.finishes.size(), 1);
        // 结束之后再 abort()：没有任何信号。
        const qsizetype chunks = record.chunkSizes.size();
        download.abort();
        QCOMPARE(record.finishes.size(), 1);
        QCOMPARE(record.chunkSizes.size(), chunks);
    }

    // start() 之前 abort() 不起作用，之后照常下载；正常结束后 abort()、在 finished 的槽里 abort() 都没有信号。
    {
        ScriptedServer server;
        QVERIFY(server.isListening());
        server.setScripts({reply(head + body)});
        PackageDownload download;
        DownloadRecorder record(&download);
        connect(&download, &PackageDownload::finished, &record.context, [&download] { download.abort(); });
        download.abort();
        QVERIFY(!record.done());
        download.start(loopbackRequest(server.url(QStringLiteral("/p.zip"))));
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        QCOMPARE(record.finishes, QStringList{QStringLiteral("ok")});
        download.abort();
        QCOMPARE(record.finishes.size(), 1);
        QVERIFY(record.body == body);
    }

    // 在 redirected 的槽里 abort()：不再连跳转目标。
    {
        ScriptedServer first;
        ScriptedServer second;
        QVERIFY(first.isListening() && second.isListening());
        first.setScripts({reply(responseHead("HTTP/1.1 302 Found",
                                             {"Location: " + second.url(QStringLiteral("/p.zip")).toEncoded()}),
                                false)});
        second.setScripts({reply(head + body)});
        PackageDownload download;
        DownloadRecorder record(&download);
        connect(&download, &PackageDownload::redirected, &record.context, [&download] { download.abort(); });
        download.start(loopbackRequest(first.url(QStringLiteral("/p.zip"))));
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        QCOMPARE(record.finishes, QStringList{QStringLiteral("error: aborted")});
        QCOMPARE(record.redirects.size(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(first.closedCount(), 1, 10000);
        QCOMPARE(second.connectionCount(), 0);
    }

    // 在 finished 或 bodyReceived 的槽里 deleteLater：不崩溃，对象随后被删除。
    for (const bool inFinished : {true, false}) {
        ScriptedServer server;
        QVERIFY(server.isListening());
        server.setScripts({reply(head + body)});
        auto *download = new PackageDownload;
        QPointer<PackageDownload> guard(download);
        int finishes = 0;
        connect(download, &PackageDownload::finished, download, [download, &finishes, inFinished] {
            ++finishes;
            if (inFinished) download->deleteLater();
        });
        if (!inFinished) {
            connect(download, &PackageDownload::bodyReceived, download, [download] { download->deleteLater(); });
        }
        download->start(loopbackRequest(server.url(QStringLiteral("/p.zip"))));
        QTRY_VERIFY_WITH_TIMEOUT(guard.isNull(), 10000);
        QCOMPARE(finishes, inFinished ? 1 : 0);
        QTRY_COMPARE_WITH_TIMEOUT(server.closedCount(), 1, 10000);
    }
}

void UpdateManifestTest::packageDownloadWorksThroughProxies()
{
    const QByteArray body = randomBytes(8 * 1024 * 1024, 8);
    ScriptedServer target;
    QVERIFY(target.isListening());
    target.setScripts({reply(responseHead("HTTP/1.1 200 OK", {"Content-Length: 8388608"}) + body)});
    const QUrl url = target.url(QStringLiteral("/p.zip"));
    const auto fetch = [&url](PackageDownload &download, const QNetworkProxy &proxy) {
        PackageDownload::Request request = loopbackRequest(url);
        request.proxyFor = [proxy](const QUrl &) { return proxy; };
        download.start(request);
    };

    // HTTP 代理：套接字经 CONNECT 隧道，明文地址也一样。
    {
        FakeConnectProxy proxy(target.port());
        QVERIFY(proxy.isListening());
        PackageDownload download;
        DownloadRecorder record(&download);
        fetch(download, QNetworkProxy(QNetworkProxy::HttpProxy, QStringLiteral("127.0.0.1"), proxy.port()));
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 20000);
        QCOMPARE(record.finishes, QStringList{QStringLiteral("ok")});
        QCOMPARE(record.body.size(), body.size());
        QCOMPARE(sha256(record.body), sha256(body));
        QCOMPARE(proxy.requestLines(),
                 QList<QByteArray>{"CONNECT 127.0.0.1:" + QByteArray::number(target.port()) + " HTTP/1.1"});
        QCOMPARE(target.connectionCount(), 1);
        QCOMPARE(requestLines(target.requestHeads().value(0)).value(0), QByteArray("GET /p.zip HTTP/1.1"));
    }

    // SOCKS5 代理。
    {
        FakeSocks5Proxy proxy;
        QVERIFY(proxy.isListening());
        PackageDownload download;
        DownloadRecorder record(&download);
        fetch(download, QNetworkProxy(QNetworkProxy::Socks5Proxy, QStringLiteral("127.0.0.1"), proxy.port()));
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 20000);
        QCOMPARE(record.finishes, QStringList{QStringLiteral("ok")});
        QCOMPARE(record.body.size(), body.size());
        QCOMPARE(sha256(record.body), sha256(body));
        QCOMPARE(proxy.targets(), QStringList{QStringLiteral("127.0.0.1:%1").arg(target.port())});
        QCOMPARE(target.connectionCount(), 2);
    }

    // 代理端口没人监听：失败，绝不改为直连。Windows 上连被拒的回环端口要等几秒，两种代理同时试。
    const quint16 closedPort = closedLoopbackPort();
    QVERIFY(closedPort != 0);
    PackageDownload viaHttp;
    PackageDownload viaSocks;
    DownloadRecorder httpRecord(&viaHttp);
    DownloadRecorder socksRecord(&viaSocks);
    fetch(viaHttp, QNetworkProxy(QNetworkProxy::HttpProxy, QStringLiteral("127.0.0.1"), closedPort));
    fetch(viaSocks, QNetworkProxy(QNetworkProxy::Socks5Proxy, QStringLiteral("127.0.0.1"), closedPort));
    QTRY_VERIFY_WITH_TIMEOUT(httpRecord.done() && socksRecord.done(), 15000);
    QVERIFY2(httpRecord.failedWithText(), qPrintable(httpRecord.finishes.join(QLatin1Char('|'))));
    QVERIFY2(socksRecord.failedWithText(), qPrintable(socksRecord.finishes.join(QLatin1Char('|'))));
    QCOMPARE(target.connectionCount(), 2);
}

void UpdateManifestTest::proxyDecisionIsRequired()
{
    ScriptedServer server;
    QVERIFY(server.isListening());
    server.setScripts({reply(responseHead("HTTP/1.1 200 OK", {"Content-Length: 1"}) + "x")});
    const QUrl url = server.url(QStringLiteral("/p.zip"));

    // proxyFor 给出 DefaultProxy（含默认构造的 QNetworkProxy()）等于没有决定，会落到应用级默认代理上：
    // 不连接，按失败结束。
    for (const QNetworkProxy &proxy :
         {QNetworkProxy(), QNetworkProxy(QNetworkProxy::DefaultProxy, QStringLiteral("127.0.0.1"), server.port())}) {
        PackageDownload download;
        DownloadRecorder record(&download);
        PackageDownload::Request request = loopbackRequest(url);
        request.proxyFor = [proxy](const QUrl &) { return proxy; };
        download.start(request);
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        QCOMPARE(record.finishes, QStringList{QStringLiteral("error: no proxy decision")});
        QVERIFY(record.started.isEmpty());
    }

    // proxyFor 为空：明确直连。这一次是服务收到的第一条连接，上面两次都没有连。
    PackageDownload download;
    DownloadRecorder record(&download);
    PackageDownload::Request request = loopbackRequest(url);
    request.proxyFor = {};
    download.start(request);
    QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
    QCOMPARE(record.finishes, QStringList{QStringLiteral("ok")});
    QCOMPARE(record.body, QByteArray("x"));
    QCOMPARE(server.connectionCount(), 1);
}

void UpdateManifestTest::partialResponseMustMatchRequest()
{
    // 206 必须与请求对得上，否则应答有误：不发 responseStarted、不交正文，状态码照实给出。
    // 写完都不断开：失败不能是靠对方断开才发现的。
    struct Row {
        const char *name;
        qint64 resumeFrom;
        QList<QByteArray> fields;
    };
    const QList<Row> rows{
        {"no Content-Range", 4096, {"Content-Length: 1044480"}},
        {"open last byte", 4096, {"Content-Range: bytes 4096-/1048576", "Content-Length: 1044480"}},
        {"unknown total", 4096, {"Content-Range: bytes 4096-1048575/*", "Content-Length: 1044480"}},
        {"first after last", 4096, {"Content-Range: bytes 4096-4095/1048576", "Content-Length: 0"}},
        {"last beyond total", 4096, {"Content-Range: bytes 4096-1048576/1048576", "Content-Length: 1044481"}},
        {"not to the end", 4096, {"Content-Range: bytes 4096-8191/1048576", "Content-Length: 4096"}},
        {"length mismatch", 4096, {"Content-Range: bytes 4096-1048575/1048576", "Content-Length: 1000"}},
        {"other start", 4096, {"Content-Range: bytes 0-1048575/1048576", "Content-Length: 1048576"}},
        {"no Range sent", 0, {"Content-Range: bytes 0-1048575/1048576", "Content-Length: 1048576"}},
        {"two ranges", 4096,
         {"Content-Range: bytes 4096-1048575/1048576", "Content-Range: bytes 8192-1048575/1048576",
          "Content-Length: 1044480"}},
    };
    for (const Row &row : rows) {
        ScriptedServer server;
        QVERIFY(server.isListening());
        server.setScripts(
            {reply(responseHead("HTTP/1.1 206 Partial Content", row.fields) + QByteArray(1000, 'x'), false)});
        PackageDownload download;
        DownloadRecorder record(&download);
        PackageDownload::Request request = loopbackRequest(server.url(QStringLiteral("/p.zip")));
        request.resumeFrom = row.resumeFrom;
        download.start(request);
        QTRY_VERIFY2_WITH_TIMEOUT(record.done(), row.name, 10000);
        QVERIFY2(record.finishes == QStringList{QStringLiteral("error: malformed response")},
                 qPrintable(QString::fromLatin1(row.name) + QLatin1Char(' ') + record.finishes.join(QLatin1Char('|'))));
        QVERIFY2(record.started.isEmpty(), row.name);
        QVERIFY2(record.chunkSizes.isEmpty(), row.name);
        QCOMPARE(download.httpStatus(), 206);
    }
}

void UpdateManifestTest::requestTargetIsEncoded()
{
    ScriptedServer server;
    QVERIFY(server.isListening());
    server.setScripts({reply(responseHead("HTTP/1.1 200 OK", {"Content-Length: 1"}) + "x")});
    // 地址里的空格和 CR LF，不管是原文里的 %0D%0A，还是经 DecodedMode 设进去的原始字符，都编码进请求行：
    // 请求行只有一行，头部行数与普通地址一样，地址加不出头部。
    const QUrl plain = server.url(QStringLiteral("/p.zip"));
    const QUrl escaped(QStringLiteral("http://127.0.0.1:") + QString::number(server.port())
                       + QStringLiteral("/a b/p.zip?x=%0D%0AX-Injected:%201"));
    QUrl raw = plain;
    raw.setPath(QStringLiteral("/a\r\nX-Path: 1/p.zip"), QUrl::DecodedMode);
    raw.setQuery(QStringLiteral("x=\r\nX-Query: 1"), QUrl::DecodedMode);
    QVERIFY2(escaped.isValid(), qPrintable(escaped.errorString()));
    QVERIFY2(raw.isValid(), qPrintable(raw.errorString()));
    for (const QUrl &url : {plain, escaped, raw}) {
        PackageDownload download;
        DownloadRecorder record(&download);
        download.start(loopbackRequest(url));
        QTRY_VERIFY_WITH_TIMEOUT(record.done(), 10000);
        QCOMPARE(record.finishes, QStringList{QStringLiteral("ok")});
    }
    const QList<QByteArray> heads = server.requestHeads();
    QCOMPARE(heads.size(), 3);
    const QList<QByteArray> plainLines = requestLines(heads.at(0));
    QCOMPARE(plainLines.size(), 6); // 请求行加 Host、User-Agent、Accept、Accept-Encoding、Connection
    QCOMPARE(requestLines(heads.at(1)).value(0), QByteArray("GET /a%20b/p.zip?x=%0D%0AX-Injected:%201 HTTP/1.1"));
    for (const QByteArray &head : heads) {
        const QList<QByteArray> lines = requestLines(head);
        QVERIFY2(lines.size() == plainLines.size(), head.constData());
        QVERIFY2(lines.first().split(' ').size() == 3 && lines.first().startsWith("GET /")
                     && lines.first().endsWith(" HTTP/1.1"),
                 head.constData());
        QCOMPARE(lines.mid(1), plainLines.mid(1));
    }
    QVERIFY2(requestLines(heads.at(2)).value(0).contains("%0D%0AX-Path:%201") && heads.at(2).contains("%0D%0AX-Query:%201"),
             heads.at(2).constData());
}

namespace {

// 下载目录里还留着的安装包文件（含 QSaveFile 的临时文件）。
QStringList packageLeftovers(const QString &version)
{
    const QDir dir(QStandardPaths::writableLocation(QStandardPaths::TempLocation)
                   + QStringLiteral("/QQCom-plus-update/") + version);
    return dir.entryList({QStringLiteral("QQCom-plus-%1-win64.zip*").arg(version)}, QDir::Files | QDir::Hidden);
}

} // namespace

// 安装包地址跳到不允许的地址（不是回环更新源的端口）：每次尝试都不连目标，按 disallowed URL 重试，4 次后报下载失败。
void UpdateManifestTest::packageRedirectMustStayAllowed()
{
    const QuietUpdateOutput quiet;
    closeUpdateNotices();
    FakeHttpServer server;
    ScriptedServer elsewhere;
    QVERIFY(server.isListening() && elsewhere.isListening());
    elsewhere.setScripts({reply(responseHead("HTTP/1.1 200 OK", {"Content-Length: 1"}) + "x")});
    setLoopbackUpdateOrigin(QUrl(server.origin()));
    const QString origin = server.origin();
    const QUrl target = elsewhere.url(QStringLiteral("/pkg.zip"));
    QVERIFY(!isAllowedUpdateUrl(target));
    server.route(QStringLiteral("/direct/"), 200,
                 manifestJson(newerManifestOverrides(origin + QStringLiteral("dl/pkg.zip"))));
    server.routeRedirect(QStringLiteral("/dl/"), target.toEncoded());
    UpdateProxy none;
    none.mode = UpdateProxy::Mode::None;

    const qint64 logStart = updateLogSize();
    UpdateService service(QStringLiteral("0.2.0"));
    service.setAcceptUpdatesWithoutPrompt(true);
    service.setDownloadTimingsForTest(FastStallMs, fastPausesMs());
    QSignalSpy done(&service, &UpdateService::checkCompleted);
    service.checkForUpdates(UpdateSources::direct(QUrl(origin + QStringLiteral("direct/stable.json"))),
                            UpdateService::CheckMode::Automatic, none);
    QVERIFY(done.wait(15000));
    QCOMPARE(done.first().first().toString(), QStringLiteral("发现新版本 0.3.0"));
    QTRY_VERIFY_WITH_TIMEOUT(updateNotice(QStringLiteral("下载失败。")), 15000);
    const QString log = updateLogSince(logStart);
    QVERIFY2(log.count(QStringLiteral("package redirect to a disallowed URL")) == 4, qPrintable(log));
    for (int attempt = 2; attempt <= 4; ++attempt) {
        QVERIFY2(log.contains(QStringLiteral("retry %1/4 after disallowed URL").arg(attempt)), qPrintable(log));
    }
    QVERIFY2(!log.contains(QStringLiteral("redirect http")), qPrintable(log));
    QCOMPARE(countPathsStartingWith(server.requestedPaths(), QStringLiteral("/dl/")), 4);
    QCOMPARE(elsewhere.connectionCount(), 0);
    QTRY_VERIFY_WITH_TIMEOUT(packageLeftovers(QStringLiteral("0.3.0")).isEmpty(), 5000);
    closeUpdateNotices();
    clearLoopbackUpdateOrigin();
}

// 正文比清单给的大小还长（应答声明的长度更大，或者干脆不给长度）：一超过就中断这一次，按 error 重试，
// 超出的部分不写盘；4 次后报下载失败。服务器发完不断开，这一次只能靠中断马上结束，不是等卡住计时到了才结束。
void UpdateManifestTest::oversizedPackageBodyIsAborted()
{
    const QuietUpdateOutput quiet;
    constexpr int manifestSize = 1024 * 1024;
    const QByteArray body = randomBytes(4 * manifestSize, 11);
    UpdateProxy none;
    none.mode = UpdateProxy::Mode::None;
    for (const bool withLength : {true, false}) {
        const char *row = withLength ? "larger Content-Length" : "no length";
        closeUpdateNotices();
        FakeHttpServer server;
        QVERIFY(server.isListening());
        setLoopbackUpdateOrigin(QUrl(server.origin()));
        const QString origin = server.origin();
        server.route(QStringLiteral("/direct/"), 200,
                     manifestJson(newerManifestOverrides(origin + QStringLiteral("dl/pkg.zip"), manifestSize)));
        if (withLength) server.routeStall(QStringLiteral("/dl/"), body.size(), body);
        else server.routeWithoutLength(QStringLiteral("/dl/"), body);

        const qint64 logStart = updateLogSize();
        UpdateService service(QStringLiteral("0.2.0"));
        service.setAcceptUpdatesWithoutPrompt(true);
        service.setDownloadTimingsForTest(FastStallMs, fastPausesMs());
        QSignalSpy done(&service, &UpdateService::checkCompleted);
        service.checkForUpdates(UpdateSources::direct(QUrl(origin + QStringLiteral("direct/stable.json"))),
                                UpdateService::CheckMode::Automatic, none);
        QVERIFY2(done.wait(15000), row);
        QTRY_VERIFY2_WITH_TIMEOUT(updateNotice(QStringLiteral("下载失败。")), row, 8000);
        const QString log = updateLogSince(logStart);
        const QString context = QString::fromLatin1(row) + QLatin1Char('\n') + log;
        QVERIFY2(log.count(QStringLiteral("package HTTP 200 body larger than the manifest size")) == 4,
                 qPrintable(context));
        QVERIFY2(!log.contains(QStringLiteral("stall abort")), qPrintable(context));
        // 写盘的字节数（重试行里的 received）不超过清单大小。
        const QRegularExpression retry(QStringLiteral(R"(retry (\d)/4 after (\S+) received (\d+))"));
        int retries = 0;
        for (auto it = retry.globalMatch(log); it.hasNext();) {
            const QRegularExpressionMatch match = it.next();
            ++retries;
            QVERIFY2(match.captured(2) == QLatin1String("error"), qPrintable(context));
            QVERIFY2(match.captured(3).toLongLong() <= manifestSize, qPrintable(context));
        }
        QVERIFY2(retries == 3, qPrintable(context));
        QCOMPARE(countPathsStartingWith(server.requestedPaths(), QStringLiteral("/dl/")), 4);
        QTRY_VERIFY2_WITH_TIMEOUT(packageLeftovers(QStringLiteral("0.3.0")).isEmpty(), row, 5000);
        closeUpdateNotices();
        clearLoopbackUpdateOrigin();
    }
}

namespace {

using FileStep = FakeHttpServer::FileStep;

// 与 UpdateService 用的安装包路径相同；续传中的部分在它后面加 ".part"。
QString packagePath()
{
    return QStandardPaths::writableLocation(QStandardPaths::TempLocation)
           + QStringLiteral("/QQCom-plus-update/0.3.0/QQCom-plus-0.3.0-win64.zip");
}

// 磁盘上 .part 的大小，不存在时为 -1。按句柄取大小（服务还开着它写时目录项里的大小可能没更新），
// 用完马上关，不挡住服务删除它。
qint64 partSize()
{
    QFile part(packagePath() + QStringLiteral(".part"));
    if (!part.open(QIODevice::ReadOnly)) return -1;
    return part.size();
}

// 测试程序旁边没有更新器脚本：校验通过后服务停在 "updater script missing"，不启动 PowerShell，也不退出。
bool noUpdaterBesideTests()
{
    const QString dir = QCoreApplication::applicationDirPath();
    return !QFileInfo::exists(dir + QStringLiteral("/qqcom-plus-updater.ps1"))
        && !QFileInfo::exists(dir + QStringLiteral("/scripts/qqcom-plus-updater.ps1"));
}

// 大小和 SHA-256 都对上时的校验行。
QString verifiedLine(const QByteArray &file)
{
    return QStringLiteral("package verify size expected %1 actual %1 sha256 expected %2 actual %2")
        .arg(file.size())
        .arg(QString::fromLatin1(sha256(file).toHex()));
}

// 一次检查加下载，不经代理：清单给出 file 的大小和 SHA-256，安装包按 steps 应答（steps 为空时由调用方配 /dl/）。
// 结束时点取消、关掉提示框，并删掉还留着的安装包文件，不在 %TEMP% 留痕迹。
// Fast：短的卡住时长和重试间隔（见 FastStallMs）；Real：不调时间参数，用产品的默认值。
enum class Timings { Fast, Real };

class PackageRun final
{
public:
    PackageRun(const QByteArray &file, const QList<FileStep> &steps, Timings timings = Timings::Fast)
        : m_service(std::make_unique<UpdateService>(QStringLiteral("0.2.0")))
    {
        if (timings == Timings::Fast) m_service->setDownloadTimingsForTest(FastStallMs, fastPausesMs());
        closeUpdateNotices();
        setLoopbackUpdateOrigin(QUrl(m_server.origin()));
        const QString origin = m_server.origin();
        const QJsonObject overrides{
            {QStringLiteral("version"), QStringLiteral("0.3.0")},
            {QStringLiteral("download"),
             downloadObject({{QStringLiteral("url"), origin + QStringLiteral("dl/pkg.zip")},
                             {QStringLiteral("size"), int(file.size())},
                             {QStringLiteral("sha256"), QString::fromLatin1(sha256(file).toHex())}})}};
        m_server.route(QStringLiteral("/direct/"), 200, manifestJson(overrides));
        if (!steps.isEmpty()) m_server.routeFile(QStringLiteral("/dl/"), file, steps);
        m_service->setAcceptUpdatesWithoutPrompt(true);
        m_logStart = updateLogSize();
    }
    ~PackageRun()
    {
        cancelDownloadDialog();
        closeUpdateNotices();
        clearLoopbackUpdateOrigin();
        QFile::setPermissions(packagePath() + QStringLiteral(".part"), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        QFile::remove(packagePath() + QStringLiteral(".part"));
        QFile::remove(packagePath());
    }
    PackageRun(const PackageRun &) = delete;
    PackageRun &operator=(const PackageRun &) = delete;

    // 只连 GitHub：清单和安装包都在 /direct/、/dl/。
    bool start() { return check(UpdateSources::direct(QUrl(m_server.origin() + QStringLiteral("direct/stable.json")))); }
    // 自动线路：清单直连 /direct/，镜像前缀是 <源>/mirror/。下载前测速的直连一项取 /directraw/，
    // 镜像一项取 /mirror/https://…，经镜像的安装包是 /mirror/http://…/dl/pkg.zip，这几条由调用方配。
    bool startAuto()
    {
        const QString origin = m_server.origin();
        const QString prefix = origin + QStringLiteral("mirror/");
        m_service->setDirectProbeUrl(QUrl(origin + QStringLiteral("directraw/stable.json")));
        return check({QUrl(origin + QStringLiteral("direct/stable.json")), false,
                      applyMirror(prefix, QUrl(QString::fromLatin1(RawManifestUrl))), prefix});
    }
    // 改这一次下载的卡住时长和重试间隔（要在 start() 之前调用）。
    void setTimings(int stallMs, const QList<int> &pausesMs) { m_service->setDownloadTimingsForTest(stallMs, pausesMs); }
    // 程序退出时那样销毁服务。
    void destroyService() { m_service.reset(); }
    QString log() const { return updateLogSince(m_logStart); }
    QList<QByteArray> ranges() const { return m_server.rangesFor(QStringLiteral("/dl/")); }
    FakeHttpServer &server() { return m_server; }

private:
    bool check(const UpdateSources &sources)
    {
        UpdateProxy none;
        none.mode = UpdateProxy::Mode::None;
        QSignalSpy done(m_service.get(), &UpdateService::checkCompleted);
        m_service->checkForUpdates(sources, UpdateService::CheckMode::Automatic, none);
        return done.wait(15000) && done.first().first().toString() == QStringLiteral("发现新版本 0.3.0");
    }

    FakeHttpServer m_server;
    std::unique_ptr<UpdateService> m_service;
    qint64 m_logStart = 0;
};

// 下载已经结束：走到了更新器那一步，或者彻底放弃。
bool downloadEnded(const QString &log)
{
    return log.contains(QStringLiteral("updater script missing")) || log.contains(QStringLiteral("download failed after"));
}

// 因文件出错放弃：以 "package file <op> failed: " 开头的一行恰好一次，紧接着就是 closing，收尾行也只有这一行。
bool gaveUpOnFile(const QString &log, const QString &op, const QString &closing)
{
    const QStringList contents = logContents(log);
    qsizetype at = -1;
    int causes = 0;
    for (qsizetype i = 0; i < contents.size(); ++i) {
        if (!contents.at(i).startsWith(QLatin1String("package file "))) continue;
        ++causes;
        at = i;
    }
    return causes == 1 && contents.at(at).startsWith(QStringLiteral("package file %1 failed: ").arg(op))
        && contents.at(at).size() > QStringLiteral("package file %1 failed: ").arg(op).size()
        && contents.value(at + 1) == closing && log.count(QStringLiteral("download failed after")) == 1;
}

#ifdef Q_OS_WIN
// 另开一个句柄，排他地锁住 path 从 offset 起的一大段（允许别人读写、删除）：别人往这段写时 WriteFile 报锁冲突。
class RegionLock final
{
public:
    RegionLock(const QString &path, qint64 offset)
    {
        m_handle = CreateFileW(reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(path).utf16()),
                               GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (m_handle == INVALID_HANDLE_VALUE) return;
        m_overlapped.Offset = DWORD(quint64(offset) & 0xffffffffu);
        m_overlapped.OffsetHigh = DWORD(quint64(offset) >> 32);
        m_locked = LockFileEx(m_handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 0x7fffffff, 0,
                              &m_overlapped);
    }
    ~RegionLock() { release(); }
    RegionLock(const RegionLock &) = delete;
    RegionLock &operator=(const RegionLock &) = delete;
    bool locked() const { return m_locked; }
    void release()
    {
        if (m_locked) UnlockFileEx(m_handle, 0, 0x7fffffff, 0, &m_overlapped);
        m_locked = false;
        if (m_handle != INVALID_HANDLE_VALUE) CloseHandle(m_handle);
        m_handle = INVALID_HANDLE_VALUE;
    }

private:
    HANDLE m_handle = INVALID_HANDLE_VALUE;
    OVERLAPPED m_overlapped{};
    bool m_locked = false;
};
#endif

FileStep cutAfter(qint64 bytes)
{
    FileStep step;
    step.cut = bytes;
    return step;
}

// 记下每条 "download failed after" 发出的那一刻 .part 还在不在。服务把每行日志同时打到 qWarning，
// 消息处理器和写日志在同一时刻被调用，不用给产品代码加钩子。其余消息照常交给原来的处理器。
class PartAtClosingLine final
{
public:
    PartAtClosingLine()
    {
        s_seen.clear();
        s_previous = qInstallMessageHandler(&PartAtClosingLine::handle);
    }
    ~PartAtClosingLine() { qInstallMessageHandler(s_previous); }
    PartAtClosingLine(const PartAtClosingLine &) = delete;
    PartAtClosingLine &operator=(const PartAtClosingLine &) = delete;
    static QList<bool> seen() { return s_seen; }

private:
    static void handle(QtMsgType type, const QMessageLogContext &context, const QString &message)
    {
        if (type == QtWarningMsg && message.startsWith(QLatin1String("QQCom-plus update: download failed after")))
            s_seen << QFileInfo::exists(packagePath() + QStringLiteral(".part"));
        if (s_previous) s_previous(type, context, message);
    }

    static inline QtMessageHandler s_previous = nullptr;
    static inline QList<bool> s_seen;
};

} // namespace

// 安装包请求发出后服务器一直不应答：卡住计时从这次尝试开始就在走，不只在两段正文之间。
void UpdateManifestTest::stallBeforeResponseLogsStall()
{
    const QuietUpdateOutput quiet;
    PackageRun run(randomBytes(4096, 31), {});
    QVERIFY(run.server().isListening());
    run.server().routeHang(QStringLiteral("/dl/"));
    QVERIFY(run.start());
    QTRY_VERIFY2_WITH_TIMEOUT(run.log().contains(QStringLiteral("retry 2/4 after")), qPrintable(run.log()), 25000);
    const QString log = run.log();
    const QStringList lines = logContents(log);
    QVERIFY2(log.contains(QStringLiteral("stall abort")), qPrintable(log));
    QVERIFY2(lines.contains(QStringLiteral("stalled package aborted")), qPrintable(log));
    QVERIFY2(!log.contains(QStringLiteral("stalled package HTTP")), qPrintable(log));
    QVERIFY2(log.contains(QStringLiteral("retry 2/4 after stall")), qPrintable(log));
}

// 一次尝试中途断了，.part 留着；下一次带 Range: bytes=N- 接着下，拼出的文件校验通过。
void UpdateManifestTest::interruptedDownloadResumesFromOffset()
{
    const QuietUpdateOutput quiet;
    QVERIFY(noUpdaterBesideTests());
    const QByteArray file = randomBytes(200 * 1024, 21);
    constexpr qint64 n = 70001;
    const QByteArray range = "bytes=" + QByteArray::number(n) + '-';
    const QString missing = QStringLiteral("updater script missing");

    struct Row {
        const char *name;
        FileStep first;
        QString failure; // 第 1 次失败的那一行
        QString retry;   // 重试行，累计数是 N
    };
    FileStep stalled = cutAfter(n);
    stalled.holdOpen = true;
    const QList<Row> rows{
        // 声明了完整长度，发到 N 就断开：PackageDownload 报连接中途断开。
        {"closed", cutAfter(n), QStringLiteral("package HTTP 200 connection closed before the body was complete"),
         QStringLiteral("retry 2/4 after error received %1").arg(n)},
        // 发到 N 就不动了：卡住被中断，.part 同样留着。
        {"stalled", stalled, QStringLiteral("stalled package HTTP 200 aborted"),
         QStringLiteral("retry 2/4 after stall received %1").arg(n)},
    };
    for (const Row &row : rows) {
        PackageRun run(file, {row.first, FileStep()});
        QVERIFY2(run.start(), row.name);
        QTRY_VERIFY2_WITH_TIMEOUT(run.log().contains(missing), qPrintable(run.log()), 25000);
        const QString log = QString::fromLatin1(row.name) + QLatin1Char('\n') + run.log();
        QCOMPARE(run.ranges(), (QList<QByteArray>{QByteArray(), range}));
        QVERIFY2(log.contains(row.failure), qPrintable(log));
        QVERIFY2(log.contains(row.retry), qPrintable(log));
        QVERIFY2(lineAfter(log, QStringLiteral("download attempt 2/4 ")) == QStringLiteral("download resume from %1").arg(n),
                 qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("response HTTP 206 ")), qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("download body received %1").arg(file.size())), qPrintable(log));
        QVERIFY2(log.contains(verifiedLine(file)), qPrintable(log));
    }

    // 上一次已经收全（声明的长度比文件长，收完文件后连接断开）：下一次不再请求，直接校验通过。
    {
        FileStep longer;
        longer.extraLength = 100;
        PackageRun run(file, {longer});
        QVERIFY(run.start());
        QTRY_VERIFY2_WITH_TIMEOUT(run.log().contains(missing), qPrintable(run.log()), 10000);
        const QString log = run.log();
        QCOMPARE(run.ranges(), QList<QByteArray>{QByteArray()});
        QVERIFY2(log.contains(QStringLiteral("retry 2/4 after error received %1").arg(file.size())), qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("download attempt 2/4 ")), qPrintable(log));
        QVERIFY2(!log.contains(QStringLiteral("download resume from")), qPrintable(log));
        QVERIFY2(log.contains(verifiedLine(file)), qPrintable(log));
    }

    // .part 比清单大小还大（只可能是别处写的）：丢掉，这一次从 0 开始，不带 Range。
    {
        PackageRun run(file, {cutAfter(n), FileStep()});
        run.setTimings(FastStallMs, actingPauseBefore(2)); // 要在第 2 次之前的间隔里动手
        QVERIFY(run.start());
        QTRY_VERIFY2_WITH_TIMEOUT(run.log().contains(QStringLiteral("retry 2/4 after error")), qPrintable(run.log()),
                                  10000);
        QFile part(packagePath() + QStringLiteral(".part"));
        QVERIFY(part.open(QIODevice::WriteOnly));
        QCOMPARE(part.write(QByteArray(file.size() + 10, 'p')), qint64(file.size() + 10));
        part.close();
        QTRY_VERIFY2_WITH_TIMEOUT(run.log().contains(missing), qPrintable(run.log()), 10000);
        const QString log = run.log();
        QCOMPARE(run.ranges(), (QList<QByteArray>{QByteArray(), QByteArray()}));
        QVERIFY2(!log.contains(QStringLiteral("download resume from")), qPrintable(log));
        QVERIFY2(log.contains(verifiedLine(file)), qPrintable(log));
    }

    // 中间一次跳到不允许的地址（一个字节都没收）：.part 留着，再下一次接着从 N 续传。
    {
        ScriptedServer elsewhere;
        QVERIFY(elsewhere.isListening());
        FileStep away;
        away.redirect = elsewhere.url(QStringLiteral("/pkg.zip")).toEncoded();
        PackageRun run(file, {cutAfter(n), away, FileStep()});
        QVERIFY(run.start());
        QTRY_VERIFY2_WITH_TIMEOUT(downloadEnded(run.log()), qPrintable(run.log()), 10000);
        const QString log = run.log();
        QCOMPARE(run.ranges(), (QList<QByteArray>{QByteArray(), range, range}));
        QVERIFY2(log.contains(QStringLiteral("package redirect to a disallowed URL")), qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("retry 3/4 after disallowed URL received %1").arg(n)), qPrintable(log));
        QVERIFY2(lineAfter(log, QStringLiteral("download attempt 3/4 ")) == QStringLiteral("download resume from %1").arg(n),
                 qPrintable(log));
        QVERIFY2(log.contains(verifiedLine(file)), qPrintable(log));
        QCOMPARE(elsewhere.connectionCount(), 0);
    }
}

// 正文正常结束却比清单小（不论分块、不给长度还是 206）：照样改名去校验，按校验不符处理，
// 安装包和 .part 都删掉，下一次不带 Range 从头下。
void UpdateManifestTest::shortBodyIsAMismatch()
{
    const QuietUpdateOutput quiet;
    QVERIFY(noUpdaterBesideTests());
    const QByteArray file = randomBytes(200 * 1024, 41);
    constexpr qint64 n = 70001;
    const QByteArray range = "bytes=" + QByteArray::number(n) + '-';

    struct Row {
        const char *name;
        QList<FileStep> steps;
        qint64 shortSize;          // 那一次收到的累计字节数
        QString retry;             // 那一次之后的重试行
        QList<QByteArray> ranges;  // 各次安装包请求带的 Range
    };
    FileStep chunked = cutAfter(n); // 分块传输，以空块正常结束
    chunked.chunked = true;
    FileStep noLength = cutAfter(n); // 不给长度，发完由服务器断开
    noLength.withLength = false;
    FileStep chunkedPartial = cutAfter(1000); // 续传的 206 用分块，只发 1000 字节就正常结束
    chunkedPartial.chunked = true;
    const QList<Row> rows{
        {"chunked 200", {chunked, FileStep()}, n, QStringLiteral("retry 2/4 after mismatch"), {QByteArray(), QByteArray()}},
        {"no-length 200", {noLength, FileStep()}, n, QStringLiteral("retry 2/4 after mismatch"),
         {QByteArray(), QByteArray()}},
        {"chunked 206", {cutAfter(n), chunkedPartial, FileStep()}, n + 1000, QStringLiteral("retry 3/4 after mismatch"),
         {QByteArray(), range, QByteArray()}},
    };
    for (const Row &row : rows) {
        PackageRun run(file, row.steps);
        QVERIFY2(run.start(), row.name);
        QTRY_VERIFY2_WITH_TIMEOUT(downloadEnded(run.log()), qPrintable(run.log()), 10000);
        const QString log = QString::fromLatin1(row.name) + QLatin1Char('\n') + run.log();
        QVERIFY2(run.ranges() == row.ranges, qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("package verify size expected %1 actual %2 ").arg(file.size()).arg(row.shortSize)),
                 qPrintable(log));
        QCOMPARE(log.count(QStringLiteral("package size or SHA-256 mismatch")), 1);
        QVERIFY2(log.contains(row.retry), qPrintable(log));
        QVERIFY2(log.contains(verifiedLine(file)), qPrintable(log));
    }

    // 自动线路先走镜像（镜像、直连交替）：镜像回一个正常结束的短网页（分块），直连给真的安装包。
    // 短网页不能当续传的前缀，第 2 次直连从 0 下，成功。
    {
        PackageRun run(file, {FileStep()});
        const QByteArray page = QByteArray("<html><body>busy, try again later</body></html>\n").repeated(20);
        FileStep pageStep;
        pageStep.chunked = true;
        run.server().routeFile(QStringLiteral("/mirror/http://"), page, {pageStep});
        run.server().route(QStringLiteral("/mirror/https://"), 200, manifestJson());
        run.server().route(QStringLiteral("/directraw/"), 200, manifestJson(), 300); // 直连慢，镜像先
        QVERIFY(run.startAuto());
        QTRY_VERIFY2_WITH_TIMEOUT(downloadEnded(run.log()), qPrintable(run.log()), 15000);
        const QString log = run.log();
        QCOMPARE(countPathsStartingWith(run.server().requestedPaths(), QStringLiteral("/mirror/http://")), 1);
        QCOMPARE(run.ranges(), QList<QByteArray>{QByteArray()});
        QVERIFY2(log.contains(QStringLiteral("package verify size expected %1 actual %2 ").arg(file.size()).arg(page.size())),
                 qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("retry 2/4 after mismatch")), qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("download route changed to direct")), qPrintable(log));
        QVERIFY2(log.contains(verifiedLine(file)), qPrintable(log));
        QVERIFY2(!log.contains(QStringLiteral("download failed after")), qPrintable(log));
    }
}

// 服务器不支持续传或回了对不上的范围：文件不会被拼坏，从头重下后校验通过。
void UpdateManifestTest::resumeFallsBackToFullDownload()
{
    const QuietUpdateOutput quiet;
    QVERIFY(noUpdaterBesideTests());
    const QByteArray file = randomBytes(200 * 1024, 22);
    constexpr qint64 n = 70001;
    const QByteArray range = "bytes=" + QByteArray::number(n) + '-';
    const QString mismatch = QStringLiteral("download resume mismatch, restarting from 0");

    struct Row {
        const char *name;
        FakeHttpServer::Resume resume;
        QStringList lines;         // 日志里依次出现的行
        QList<QByteArray> ranges; // 各次安装包请求带的 Range
    };
    const QList<Row> rows{
        // 忽略 Range 回 200 全文：清空 .part 从头写，累计数从 0 算，文件不是前缀重复的。
        {"ignores Range", FakeHttpServer::Resume::Ignore,
         {QStringLiteral("download resume from %1").arg(n), QStringLiteral("response HTTP 200 "),
          QStringLiteral("download resume refused (HTTP 200), restarting from 0"),
          QStringLiteral("download body received %1").arg(file.size())},
         {QByteArray(), range}},
        // 206 但起点不是 N：这一次失败，删掉 .part，下一次不带 Range。
        {"wrong start", FakeHttpServer::Resume::WrongStart,
         {QStringLiteral("package HTTP 206 malformed response"), mismatch, QStringLiteral("retry 3/4 after error")},
         {QByteArray(), range, QByteArray()}},
        // 206 但总长不是清单大小。
        {"wrong total", FakeHttpServer::Resume::WrongTotal,
         {QStringLiteral("response HTTP 206 "),
          QStringLiteral("package HTTP 206 content range total is not the manifest size"), mismatch,
          QStringLiteral("retry 3/4 after error")},
         {QByteArray(), range, QByteArray()}},
        // 416。
        {"416", FakeHttpServer::Resume::Unsatisfiable,
         {QStringLiteral("package HTTP 416 unexpected HTTP status"), mismatch, QStringLiteral("retry 3/4 after error")},
         {QByteArray(), range, QByteArray()}},
    };
    for (const Row &row : rows) {
        FileStep second;
        second.resume = row.resume;
        PackageRun run(file, {cutAfter(n), second, FileStep()});
        QVERIFY2(run.start(), row.name);
        QTRY_VERIFY2_WITH_TIMEOUT(run.log().contains(QStringLiteral("updater script missing")), qPrintable(run.log()),
                                  15000);
        const QString log = QString::fromLatin1(row.name) + QLatin1Char('\n') + run.log();
        QVERIFY2(run.ranges() == row.ranges, qPrintable(log));
        const QStringList contents = logContents(log);
        qsizetype at = 0;
        for (const QString &line : row.lines) {
            while (at < contents.size() && !contents.at(at).startsWith(line)) ++at;
            QVERIFY2(at < contents.size(), qPrintable(line + QLatin1Char('\n') + log));
            ++at;
        }
        if (row.resume == FakeHttpServer::Resume::WrongTotal) {
            QVERIFY2(contents.contains(QStringLiteral("package HTTP 206 content range total is not the manifest size")),
                     qPrintable(log));
        }
        QVERIFY2(log.contains(verifiedLine(file)), qPrintable(log));
        QVERIFY2(!log.contains(QStringLiteral("SHA-256 mismatch")), qPrintable(log));
    }
}

// 续传拼出的文件 SHA-256 不对：.part 与安装包都被删，下一次请求不带 Range，从头下完校验通过。
void UpdateManifestTest::mismatchAfterResumeRestartsFromZero()
{
    const QuietUpdateOutput quiet;
    QVERIFY(noUpdaterBesideTests());
    const QByteArray file = randomBytes(200 * 1024, 23);
    constexpr qint64 n = 70001;
    FileStep foreign; // 范围对得上，内容却是另一个文件的
    foreign.content = randomBytes(file.size(), 24);
    PackageRun run(file, {cutAfter(n), foreign, FileStep()});
    run.setTimings(FastStallMs, actingPauseBefore(3)); // 在第 3 次之前的间隔里检查残留
    QVERIFY(run.start());
    QTRY_VERIFY2_WITH_TIMEOUT(run.log().contains(QStringLiteral("retry 3/4 after mismatch")), qPrintable(run.log()),
                              10000);
    const QStringList leftovers = packageLeftovers(QStringLiteral("0.3.0"));
    QVERIFY2(leftovers.isEmpty(), qPrintable(leftovers.join(QLatin1Char(' '))));
    QTRY_VERIFY2_WITH_TIMEOUT(run.log().contains(QStringLiteral("updater script missing")), qPrintable(run.log()),
                              10000);
    const QString log = run.log();
    QCOMPARE(run.ranges(), (QList<QByteArray>{QByteArray(), "bytes=" + QByteArray::number(n) + '-', QByteArray()}));
    QCOMPARE(log.count(QStringLiteral("download resume from")), 1);
    QCOMPARE(log.count(QStringLiteral("package size or SHA-256 mismatch")), 1);
    QVERIFY2(log.contains(verifiedLine(file)), qPrintable(log));
}

// 下载彻底放弃时最后一行写明尝试次数和最后一次的原因；清单取不到时记 check failed。
void UpdateManifestTest::downloadFailureIsLogged()
{
    const QuietUpdateOutput quiet;
    const QByteArray file = randomBytes(200 * 1024, 25);
    constexpr qint64 n = 70001;

    // 4 次都在正文中途断开（之后每次续传 1000 字节就断）。记收尾行的那一刻 .part 已经删掉了：
    // 磁盘满时日志可能写不进去，先腾出地方再记。
    {
        const PartAtClosingLine watch;
        PackageRun run(file, {cutAfter(n), cutAfter(1000)});
        QVERIFY(run.start());
        QTRY_VERIFY2_WITH_TIMEOUT(updateNotice(QStringLiteral("下载失败。")), qPrintable(run.log()), 10000);
        const QString log = run.log();
        QVERIFY2(log.contains(QStringLiteral("retry 4/4 after error received %1").arg(n + 2000)), qPrintable(log));
        QVERIFY2(lastLine(log) == QStringLiteral("download failed after 4 attempts (error)"), qPrintable(log));
        QCOMPARE(log.count(QStringLiteral("download failed after")), 1);
        QCOMPARE(PartAtClosingLine::seen(), QList<bool>{false});
    }
    // 4 次都校验不过。
    {
        FileStep foreign;
        foreign.content = randomBytes(file.size(), 26);
        PackageRun run(file, {foreign});
        QVERIFY(run.start());
        QTRY_VERIFY2_WITH_TIMEOUT(updateNotice(QStringLiteral("更新文件不完整，已取消安装。")), qPrintable(run.log()), 10000);
        const QString log = run.log();
        QCOMPARE(log.count(QStringLiteral("package size or SHA-256 mismatch")), 4);
        QVERIFY2(lastLine(log) == QStringLiteral("download failed after 4 attempts (mismatch)"),
                 qPrintable(log));
    }
    // 4 次都跳到不允许的地址。
    {
        ScriptedServer elsewhere;
        QVERIFY(elsewhere.isListening());
        PackageRun run(file, {});
        run.server().routeRedirect(QStringLiteral("/dl/"), elsewhere.url(QStringLiteral("/pkg.zip")).toEncoded());
        QVERIFY(run.start());
        QTRY_VERIFY2_WITH_TIMEOUT(updateNotice(QStringLiteral("下载失败。")), qPrintable(run.log()), 10000);
        const QString log = run.log();
        QVERIFY2(lastLine(log) == QStringLiteral("download failed after 4 attempts (disallowed URL)"),
                 qPrintable(log));
        QCOMPARE(elsewhere.connectionCount(), 0);
    }
    // 清单取不到（404）。
    {
        FakeHttpServer server;
        QVERIFY(server.isListening());
        setLoopbackUpdateOrigin(QUrl(server.origin()));
        const qint64 logStart = updateLogSize();
        UpdateService service(QStringLiteral("0.2.0"));
        QSignalSpy done(&service, &UpdateService::checkCompleted);
        UpdateProxy none;
        none.mode = UpdateProxy::Mode::None;
        service.checkForUpdates(UpdateSources::direct(QUrl(server.origin() + QStringLiteral("direct/stable.json"))),
                                UpdateService::CheckMode::Automatic, none);
        QVERIFY(done.wait(15000));
        QCOMPARE(done.first().first().toString(), QStringLiteral("检查更新失败"));
        const QString log = updateLogSince(logStart);
        QVERIFY2(lastLine(log) == QStringLiteral("check failed"), qPrintable(log));
        QCOMPARE(log.count(QStringLiteral("check failed")), 1);
        clearLoopbackUpdateOrigin();
    }
}

// 成功、最终失败、下载中取消、重试间隔里取消、校验不过之后，磁盘上都不留 .part；
// 开始下载时留着的旧 .part 和旧安装包被删掉，第 1 次请求不带 Range。连接出错后 .part 留着等续传。
void UpdateManifestTest::partialFileNeverOutlivesTheDownload()
{
    const QuietUpdateOutput quiet;
    QVERIFY(noUpdaterBesideTests());
    const QByteArray file = randomBytes(200 * 1024, 27);
    constexpr qint64 n = 70001;
    const QString version = QStringLiteral("0.3.0");

    // 旧的 .part 与安装包：开始下载时删掉，从 0 下，成功后（改名成安装包）不留 .part。
    {
        PackageRun run(file, {FileStep()});
        QVERIFY(QDir().mkpath(QFileInfo(packagePath()).absolutePath()));
        for (const QString &path : {packagePath() + QStringLiteral(".part"), packagePath()}) {
            QFile stale(path);
            QVERIFY(stale.open(QIODevice::WriteOnly));
            QCOMPARE(stale.write(QByteArray(5000, 's')), qint64(5000));
        }
        QVERIFY(run.start());
        QTRY_VERIFY2_WITH_TIMEOUT(run.log().contains(QStringLiteral("updater script missing")), qPrintable(run.log()),
                                  10000);
        const QString log = run.log();
        QCOMPARE(run.ranges(), QList<QByteArray>{QByteArray()});
        QVERIFY2(log.contains(verifiedLine(file)), qPrintable(log));
        QVERIFY2(packageLeftovers(version).isEmpty(), qPrintable(packageLeftovers(version).join(QLatin1Char(' '))));
    }
    // 4 次都失败：每次都接着上一次的 .part 续传，最后删掉。
    {
        PackageRun run(file, {cutAfter(n), cutAfter(1000)});
        QVERIFY(run.start());
        QTRY_VERIFY2_WITH_TIMEOUT(updateNotice(QStringLiteral("下载失败。")), qPrintable(run.log()), 10000);
        const QString log = run.log();
        QCOMPARE(log.count(QStringLiteral("download resume from")), 3);
        QVERIFY2(packageLeftovers(version).isEmpty(), qPrintable(packageLeftovers(version).join(QLatin1Char(' '))));
    }
    // 收正文时取消。
    {
        FileStep hold = cutAfter(n);
        hold.holdOpen = true;
        PackageRun run(file, {hold});
        run.setTimings(ActingStallMs, fastPausesMs()); // 收到 N 之后连接停着，要在卡住计时到之前取消
        QVERIFY(run.start());
        QTRY_COMPARE_WITH_TIMEOUT(partSize(), n, 10000);
        cancelDownloadDialog();
        QVERIFY2(packageLeftovers(version).isEmpty(), qPrintable(packageLeftovers(version).join(QLatin1Char(' '))));
        QVERIFY2(run.log().contains(QStringLiteral("download canceled received %1").arg(n)), qPrintable(run.log()));
    }
    // 连接出错后 .part 留着；在重试间隔里取消就删掉，也不再发下一次请求。
    {
        PackageRun run(file, {cutAfter(n), FileStep()});
        run.setTimings(FastStallMs, actingPauseBefore(2)); // 要在第 2 次之前的间隔里动手
        QVERIFY(run.start());
        QTRY_VERIFY2_WITH_TIMEOUT(run.log().contains(QStringLiteral("retry 2/4 after error")), qPrintable(run.log()),
                                  10000);
        QCOMPARE(partSize(), n);
        cancelDownloadDialog();
        QVERIFY2(packageLeftovers(version).isEmpty(), qPrintable(packageLeftovers(version).join(QLatin1Char(' '))));
        QTest::qWait(ActingPauseMs + 300); // 越过这段重试间隔
        QCOMPARE(run.ranges().size(), 1);
        QVERIFY2(packageLeftovers(version).isEmpty(), qPrintable(packageLeftovers(version).join(QLatin1Char(' '))));
    }
    // 校验不过：安装包和 .part 都删掉，下一次从头下。
    {
        FileStep foreign;
        foreign.content = randomBytes(file.size(), 28);
        PackageRun run(file, {foreign});
        run.setTimings(FastStallMs, actingPauseBefore(2)); // 在第 2 次之前的间隔里检查残留
        QVERIFY(run.start());
        QTRY_VERIFY2_WITH_TIMEOUT(run.log().contains(QStringLiteral("retry 2/4 after mismatch")), qPrintable(run.log()),
                                  10000);
        QVERIFY2(packageLeftovers(version).isEmpty(), qPrintable(packageLeftovers(version).join(QLatin1Char(' '))));
    }
    // 续传的请求发出后还没有应答就取消：已有 N 字节的 .part 删掉。
    {
        FileStep silent;
        silent.silent = true;
        PackageRun run(file, {cutAfter(n), silent});
        run.setTimings(ActingStallMs, fastPausesMs()); // 第 2 次一直没有应答，要在卡住计时到之前取消
        QVERIFY(run.start());
        QTRY_COMPARE_WITH_TIMEOUT(run.ranges().size(), 2, 10000);
        QCOMPARE(partSize(), n);
        cancelDownloadDialog();
        QVERIFY2(packageLeftovers(version).isEmpty(), qPrintable(packageLeftovers(version).join(QLatin1Char(' '))));
        QVERIFY2(run.log().contains(QStringLiteral("download canceled received %1").arg(n)), qPrintable(run.log()));
    }
    // 自动线路下载前测速时取消：旧 .part 在开始下载时已删，取消后也不留任何文件，不发安装包请求。
    {
        PackageRun run(file, {FileStep()});
        run.server().routeHang(QStringLiteral("/directraw/"));
        run.server().routeHang(QStringLiteral("/mirror/https://"));
        QVERIFY(QDir().mkpath(QFileInfo(packagePath()).absolutePath()));
        QFile stale(packagePath() + QStringLiteral(".part"));
        QVERIFY(stale.open(QIODevice::WriteOnly));
        QCOMPARE(stale.write(QByteArray(5000, 's')), qint64(5000));
        stale.close();
        QVERIFY(run.startAuto());
        QTRY_VERIFY_WITH_TIMEOUT(run.log().contains(QStringLiteral("download probe direct")), 5000);
        QVERIFY2(packageLeftovers(version).isEmpty(), qPrintable(packageLeftovers(version).join(QLatin1Char(' '))));
        cancelDownloadDialog();
        QTest::qWait(300);
        QVERIFY2(packageLeftovers(version).isEmpty(), qPrintable(packageLeftovers(version).join(QLatin1Char(' '))));
        QVERIFY(run.ranges().isEmpty());
        QCOMPARE(countPathsStartingWith(run.server().requestedPaths(), QStringLiteral("/mirror/http://")), 0);
    }
    // 下载进行中服务被销毁（程序退出）：.part 不留在磁盘上。
    {
        FileStep hold = cutAfter(n);
        hold.holdOpen = true;
        PackageRun run(file, {hold});
        run.setTimings(ActingStallMs, fastPausesMs()); // 收到 N 之后连接停着，要在卡住计时到之前销毁
        QVERIFY(run.start());
        QTRY_COMPARE_WITH_TIMEOUT(partSize(), n, 10000);
        run.destroyService();
        QVERIFY2(packageLeftovers(version).isEmpty(), qPrintable(packageLeftovers(version).join(QLatin1Char(' '))));
    }
}

// 安装包文件出错（删不掉、打不开、写不进、改不了名）：就此放弃，先记 "package file <op> failed: <错误>"，
// 紧接着记 "download failed after <n> attempts (write failed)"，提示「无法保存更新文件。」。
void UpdateManifestTest::fileErrorsEndTheDownload()
{
    const QuietUpdateOutput quiet;
    QVERIFY(noUpdaterBesideTests());
    const QByteArray file = randomBytes(200 * 1024, 29);
    constexpr qint64 n = 70001;
    const QString notice = QStringLiteral("无法保存更新文件。");
    const QString part = packagePath() + QStringLiteral(".part");

    // 开始下载时旧的 .part 被别的句柄占着、删不掉：不接着旧内容下，一个安装包请求都不发。
    {
        PackageRun run(file, {FileStep()});
        QVERIFY(QDir().mkpath(QFileInfo(packagePath()).absolutePath()));
        {
            QFile held(part); // Qt 打开文件时不允许别人删除
            QVERIFY(held.open(QIODevice::WriteOnly));
            QCOMPARE(held.write(QByteArray(5000, 's')), qint64(5000));
            QVERIFY(held.flush());
            QVERIFY(run.start());
            QTRY_VERIFY2_WITH_TIMEOUT(updateNotice(notice), qPrintable(run.log()), 5000);
        }
        QTest::qWait(300); // 真有请求发出的话，回环上早就到了
        QVERIFY(run.ranges().isEmpty());
        const QString log = run.log();
        QVERIFY2(gaveUpOnFile(log, QStringLiteral("remove"), QStringLiteral("download failed after 0 attempts (write failed)")),
                 qPrintable(log));
    }
    // 续传前 .part 变成只读：打不开。
    {
        PackageRun run(file, {cutAfter(n), FileStep()});
        run.setTimings(FastStallMs, actingPauseBefore(2)); // 要在第 2 次之前的间隔里动手
        QVERIFY(run.start());
        QTRY_VERIFY2_WITH_TIMEOUT(run.log().contains(QStringLiteral("retry 2/4 after error")), qPrintable(run.log()),
                                  10000);
        QVERIFY(QFile::setPermissions(part, QFileDevice::ReadOwner));
        QTRY_VERIFY2_WITH_TIMEOUT(updateNotice(notice), qPrintable(run.log()), 5000);
        const QString log = run.log();
        QVERIFY2(gaveUpOnFile(log, QStringLiteral("open"), QStringLiteral("download failed after 2 attempts (write failed)")),
                 qPrintable(log));
        QCOMPARE(run.ranges().size(), 1);
    }
#ifdef Q_OS_WIN
    // 续传时要写的那段被另一个句柄锁住：写不进。
    {
        PackageRun run(file, {cutAfter(n), FileStep()});
        run.setTimings(FastStallMs, actingPauseBefore(2)); // 要在第 2 次之前的间隔里动手
        QVERIFY(run.start());
        QTRY_VERIFY2_WITH_TIMEOUT(run.log().contains(QStringLiteral("retry 2/4 after error")), qPrintable(run.log()),
                                  10000);
        RegionLock lock(part, n);
        QVERIFY(lock.locked());
        QTRY_VERIFY2_WITH_TIMEOUT(updateNotice(notice), qPrintable(run.log()), 5000);
        lock.release();
        const QString log = run.log();
        QVERIFY2(gaveUpOnFile(log, QStringLiteral("write"), QStringLiteral("download failed after 2 attempts (write failed)")),
                 qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("download resume from %1").arg(n)), qPrintable(log));
        QTRY_VERIFY2_WITH_TIMEOUT(packageLeftovers(QStringLiteral("0.3.0")).isEmpty(),
                                  qPrintable(packageLeftovers(QStringLiteral("0.3.0")).join(QLatin1Char(' '))), 2000);
    }
#endif
    // 收全后改名不成（.part 被别的句柄占着）：不校验、不启动更新器，也不再重试。
    {
        FileStep longer; // 声明的长度更长：收完文件连接就断，下一次 .part 已经收全，直接改名
        longer.extraLength = 100;
        PackageRun run(file, {longer});
        run.setTimings(FastStallMs, actingPauseBefore(2)); // 要在第 2 次之前的间隔里占住 .part
        QVERIFY(run.start());
        QTRY_VERIFY2_WITH_TIMEOUT(run.log().contains(QStringLiteral("retry 2/4 after error")), qPrintable(run.log()),
                                  10000);
        QFile held(part);
        QVERIFY(held.open(QIODevice::ReadOnly));
        QTRY_VERIFY2_WITH_TIMEOUT(updateNotice(notice), qPrintable(run.log()), 5000);
        held.close();
        const QString log = run.log();
        QVERIFY2(!log.contains(QStringLiteral("package verify")), qPrintable(log));
        QVERIFY2(gaveUpOnFile(log, QStringLiteral("rename"), QStringLiteral("download failed after 2 attempts (write failed)")),
                 qPrintable(log));
        QVERIFY2(!QFileInfo::exists(packagePath()), qPrintable(log));
    }
}

// 带 Range 的续传请求收到长度不是清单大小的 200（例如镜像的拦截页）：不清空 .part，这一次按 error 失败，
// 下一次接着从 N 续传。长度等于清单大小或不知道长度的 200 仍按「不支持续传」清空重下（见 resumeFallsBackToFullDownload）。
void UpdateManifestTest::wrongPageOnResumeKeepsPartialFile()
{
    const QuietUpdateOutput quiet;
    QVERIFY(noUpdaterBesideTests());
    const QByteArray file = randomBytes(200 * 1024, 51);
    constexpr qint64 n = 70001;
    const QByteArray range = "bytes=" + QByteArray::number(n) + '-';
    const QByteArray page = QByteArray("<html><body>please wait</body></html>\n").repeated(30);
    const QString wrongLength = QStringLiteral("package HTTP 200 content length is not the manifest size");

    // 只连 GitHub：第 2 次（带 Range）回了一个短网页，第 3 次正常续传。
    {
        FileStep wrongPage;
        wrongPage.resume = FakeHttpServer::Resume::Ignore;
        wrongPage.content = page;
        PackageRun run(file, {cutAfter(n), wrongPage, FileStep()});
        run.setTimings(FastStallMs, actingPauseBefore(3)); // 在第 3 次之前的间隔里量 .part
        QVERIFY(run.start());
        QTRY_VERIFY2_WITH_TIMEOUT(run.log().contains(QStringLiteral("retry 3/4 after error")), qPrintable(run.log()),
                                  10000);
        QCOMPARE(partSize(), n); // 网页一个字节都没写进去，前面收到的也没丢
        QTRY_VERIFY2_WITH_TIMEOUT(downloadEnded(run.log()), qPrintable(run.log()), 10000);
        const QString log = run.log();
        QCOMPARE(run.ranges(), (QList<QByteArray>{QByteArray(), range, range}));
        QVERIFY2(logContents(log).contains(wrongLength), qPrintable(log));
        QVERIFY2(!log.contains(QStringLiteral("download resume refused")), qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("retry 3/4 after error received %1").arg(n)), qPrintable(log));
        QVERIFY2(lineAfter(log, QStringLiteral("download attempt 3/4 ")) == QStringLiteral("download resume from %1").arg(n),
                 qPrintable(log));
        QVERIFY2(log.contains(verifiedLine(file)), qPrintable(log));
    }
    // 自动线路，直连先：直连收到一半断了，镜像对续传请求回短网页，再回到直连续传成功。
    {
        PackageRun run(file, {cutAfter(n), FileStep()});
        FileStep pageStep;
        pageStep.resume = FakeHttpServer::Resume::Ignore;
        run.server().routeFile(QStringLiteral("/mirror/http://"), page, {pageStep});
        run.server().route(QStringLiteral("/mirror/https://"), 200, manifestJson(), 300); // 镜像慢，直连先
        run.server().route(QStringLiteral("/directraw/"), 200, manifestJson());
        QVERIFY(run.startAuto());
        QTRY_VERIFY2_WITH_TIMEOUT(downloadEnded(run.log()), qPrintable(run.log()), 15000);
        const QString log = run.log();
        QCOMPARE(run.ranges(), (QList<QByteArray>{QByteArray(), range}));
        QCOMPARE(run.server().rangesFor(QStringLiteral("/mirror/http://")), QList<QByteArray>{range});
        QVERIFY2(logContents(log).contains(wrongLength), qPrintable(log));
        QVERIFY2(!log.contains(QStringLiteral("download resume refused")), qPrintable(log));
        QCOMPARE(log.count(QStringLiteral("download resume from %1").arg(n)), 2);
        QVERIFY2(log.contains(verifiedLine(file)), qPrintable(log));
        QVERIFY2(!log.contains(QStringLiteral("SHA-256 mismatch")), qPrintable(log));
    }
}

// 最后一次尝试失败了，但 .part 已经收全：不放弃，照样改名校验，走到更新器那一步。
void UpdateManifestTest::completePartIsVerifiedOnLastAttempt()
{
    const QuietUpdateOutput quiet;
    QVERIFY(noUpdaterBesideTests());
    const QByteArray file = randomBytes(200 * 1024, 52);
    ScriptedServer elsewhere;
    QVERIFY(elsewhere.isListening());
    FileStep away; // 前 3 次都跳到不允许的地址，很快失败，一个字节都不收
    away.redirect = elsewhere.url(QStringLiteral("/pkg.zip")).toEncoded();

    struct Row {
        const char *name;
        FileStep last;
        QString failure; // 第 4 次的失败行
        int timeoutMs;
    };
    FileStep held; // 不给长度，整个文件发完却一直不断开：FastStallMs 后被当成卡住中断
    held.withLength = false;
    held.holdOpen = true;
    FileStep longer; // 声明的长度更长，发完整个文件就断开：按连接出错失败
    longer.extraLength = 100;
    const QList<Row> rows{
        {"stalled", held, QStringLiteral("stalled package HTTP 200 aborted"), 25000},
        {"closed", longer, QStringLiteral("package HTTP 200 connection closed before the body was complete"), 10000},
    };
    for (const Row &row : rows) {
        PackageRun run(file, {away, away, away, row.last});
        QVERIFY2(run.start(), row.name);
        QTRY_VERIFY2_WITH_TIMEOUT(downloadEnded(run.log()), qPrintable(run.log()), row.timeoutMs);
        const QString log = QString::fromLatin1(row.name) + QLatin1Char('\n') + run.log();
        QVERIFY2(log.contains(QStringLiteral("retry 4/4 after disallowed URL")), qPrintable(log));
        QVERIFY2(logContents(log).contains(row.failure), qPrintable(log));
        QVERIFY2(log.contains(verifiedLine(file)), qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("updater script missing")), qPrintable(log));
        QVERIFY2(!log.contains(QStringLiteral("download failed after")), qPrintable(log));
        QCOMPARE(run.ranges().size(), 4);
    }
    QCOMPARE(elsewhere.connectionCount(), 0);
}

namespace {

// 日志里内容以 from 开头的第一行，到它之后内容以 to 开头的第一行，相隔多少毫秒（按行首的时间戳）；找不到时为 -1。
qint64 logGapMs(const QString &log, const QString &from, const QString &to)
{
    QDateTime start;
    for (const QString &raw : log.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QString line = raw.trimmed();
        const QString content = line.section(QLatin1Char(' '), 1);
        const QDateTime stamp = QDateTime::fromString(line.section(QLatin1Char(' '), 0, 0), Qt::ISODateWithMs);
        if (!start.isValid()) {
            if (content.startsWith(from)) start = stamp;
            continue;
        }
        if (content.startsWith(to)) return stamp.isValid() ? start.msecsTo(stamp) : -1;
    }
    return -1;
}

// 第 2、3、4 次尝试之前各等了多久：从 "retry k/4 after" 那一行（排好下一次）到 "download attempt k/4" 那一行（开始下一次）。
QList<qint64> retryGaps(const QString &log)
{
    QList<qint64> gaps;
    for (int attempt = 2; attempt <= 4; ++attempt) {
        gaps << logGapMs(log, QStringLiteral("retry %1/4 after").arg(attempt),
                         QStringLiteral("download attempt %1/4 ").arg(attempt));
    }
    return gaps;
}

// 实际间隔与设定的对得上：Qt 的粗粒度定时器最多可能提前约 5%，机器忙时会晚一些。
bool gapMatches(qint64 gapMs, int pauseMs, int lateSlackMs)
{
    return gapMs >= pauseMs * 94 / 100 - 20 && gapMs <= pauseMs + lateSlackMs;
}

// 依次变长的各段间隔，按 gapMatches 允许的范围两两不重叠：哪一段用错了设定值都对不上。
bool gapWindowsApart(const QList<int> &pausesMs, int lateSlackMs)
{
    for (qsizetype i = 0; i + 1 < pausesMs.size(); ++i) {
        if (pausesMs.at(i) + lateSlackMs >= pausesMs.at(i + 1) * 94 / 100 - 20) return false;
    }
    return true;
}

QString gapsText(const QList<qint64> &gaps)
{
    QStringList parts;
    for (const qint64 gap : gaps) parts << QString::number(gap);
    return QStringLiteral("gaps ms: ") + parts.join(QLatin1Char(' '));
}

int visibleProgressDialogs()
{
    int count = 0;
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        if (qobject_cast<QProgressDialog *>(widget) && widget->isVisible()) ++count;
    }
    return count;
}

} // namespace

// 重试间隔一次比一次长，按设定的顺序等；在最长的那段里取消，下载马上结束，.part 删掉，不会再开始下一次。
void UpdateManifestTest::retryPausesGrow()
{
    const QuietUpdateOutput quiet;
    const QByteArray file = randomBytes(200 * 1024, 61);
    constexpr qint64 n = 70001;

    // 三段间隔依次是 200、1000、2200 ms。每段允许晚到 700 ms（机器忙时），三段允许的范围仍互不重叠。
    const QList<int> pauses{200, 1000, 2200};
    constexpr int lateSlackMs = 700;
    QVERIFY(gapWindowsApart(pauses, lateSlackMs));

    // 4 次都在正文中途断开（之后每次续传 1000 字节就断）。
    {
        PackageRun run(file, {cutAfter(n), cutAfter(1000)});
        run.setTimings(FastStallMs, pauses);
        QVERIFY(run.start());
        QTRY_VERIFY2_WITH_TIMEOUT(downloadEnded(run.log()), qPrintable(run.log()), 15000);
        const QString log = run.log();
        const QList<qint64> gaps = retryGaps(log);
        const QString context = gapsText(gaps) + QLatin1Char('\n') + log;
        for (int i = 0; i < 3; ++i) QVERIFY2(gapMatches(gaps.at(i), pauses.at(i), lateSlackMs), qPrintable(context));
        QVERIFY2(lastLine(log) == QStringLiteral("download failed after 4 attempts (error)"), qPrintable(context));
    }
    // 最长的一段（第 4 次之前，2200 ms）里取消：看到 retry 4/4 就动手，离这段间隔结束还有 2 秒左右。
    {
        PackageRun run(file, {cutAfter(n), cutAfter(1000)});
        run.setTimings(FastStallMs, pauses);
        QVERIFY(run.start());
        QTRY_VERIFY2_WITH_TIMEOUT(run.log().contains(QStringLiteral("retry 4/4 after error")), qPrintable(run.log()),
                                  10000);
        QCOMPARE(partSize(), n + 2000);
        cancelDownloadDialog();
        QCOMPARE(visibleProgressDialogs(), 0);
        QVERIFY2(packageLeftovers(QStringLiteral("0.3.0")).isEmpty(),
                 qPrintable(packageLeftovers(QStringLiteral("0.3.0")).join(QLatin1Char(' '))));
        QVERIFY2(run.log().contains(QStringLiteral("download canceled received %1").arg(n + 2000)), qPrintable(run.log()));
        QTest::qWait(pauses.last() + 300); // 越过原本的那段间隔
        const QString log = run.log();
        QCOMPARE(run.ranges().size(), 3);
        QVERIFY2(!log.contains(QStringLiteral("download attempt 4/4")), qPrintable(log));
        QVERIFY2(!log.contains(QStringLiteral("download failed after")), qPrintable(log));
        QVERIFY2(packageLeftovers(QStringLiteral("0.3.0")).isEmpty(), qPrintable(log));
    }
}

// 不调时间参数时，三段重试间隔是 400、3000、8000 ms。每次都很快失败（跳到不允许的地址），按真实时间量。
void UpdateManifestTest::defaultRetryPauses()
{
    const QuietUpdateOutput quiet;
    ScriptedServer elsewhere;
    QVERIFY(elsewhere.isListening());
    FileStep away;
    away.redirect = elsewhere.url(QStringLiteral("/pkg.zip")).toEncoded();
    PackageRun run(randomBytes(4096, 62), {away}, Timings::Real);
    QVERIFY(run.start());
    QTRY_VERIFY2_WITH_TIMEOUT(downloadEnded(run.log()), qPrintable(run.log()), 20000);
    const QString log = run.log();
    const QList<qint64> gaps = retryGaps(log);
    const QString context = gapsText(gaps) + QLatin1Char('\n') + log;
    const QList<int> defaults{400, 3000, 8000};
    constexpr int lateSlackMs = 1500;
    QVERIFY(gapWindowsApart(defaults, lateSlackMs));
    for (int i = 0; i < 3; ++i) QVERIFY2(gapMatches(gaps.at(i), defaults.at(i), lateSlackMs), qPrintable(context));
    QVERIFY2(lastLine(log) == QStringLiteral("download failed after 4 attempts (disallowed URL)"), qPrintable(context));
    QCOMPARE(elsewhere.connectionCount(), 0);
}

// 仅测试用的时间参数取值不当：卡住时长 0 不采用（仍是原来的值，不会一开始就判成卡住），
// 重试间隔里的负数和 0 都按 0。正常的小包照样续传下完、校验通过，两次重试之前几乎不等。
void UpdateManifestTest::downloadTimingsAreClamped()
{
    const QuietUpdateOutput quiet;
    // 负的间隔原样交给 QTimer 时 Qt 会警告并改用 1 ms：出现这条警告就说明负数没有按 0 处理。
    QTest::failOnWarning(QRegularExpression(QStringLiteral("negative interval")));
    QVERIFY(noUpdaterBesideTests());
    const QByteArray file = randomBytes(200 * 1024, 63);
    constexpr qint64 n = 70001;
    // 第 1 次发到 N 就断开，第 2 次续传 1000 字节就断开，第 3 次续传到结尾：两段间隔分别是 -5 和 0。
    PackageRun run(file, {cutAfter(n), cutAfter(1000), FileStep()});
    run.setTimings(ActingStallMs, fastPausesMs()); // 先定一个宽裕的卡住时长，下面的 0 应当不改它
    run.setTimings(0, {-5, 0});
    QVERIFY(run.start());
    QTRY_VERIFY2_WITH_TIMEOUT(downloadEnded(run.log()), qPrintable(run.log()), 10000);
    const QString log = run.log();
    const QList<qint64> gaps = retryGaps(log);
    const QString context = gapsText(gaps) + QLatin1Char('\n') + log;
    QVERIFY2(!log.contains(QStringLiteral("stall abort")), qPrintable(context));
    QVERIFY2(!log.contains(QStringLiteral("stalled package")), qPrintable(context));
    QVERIFY2(log.contains(QStringLiteral("retry 2/4 after error received %1").arg(n)), qPrintable(context));
    QVERIFY2(log.contains(QStringLiteral("retry 3/4 after error received %1").arg(n + 1000)), qPrintable(context));
    QCOMPARE(run.ranges(), (QList<QByteArray>{QByteArray(), "bytes=" + QByteArray::number(n) + '-',
                                              "bytes=" + QByteArray::number(n + 1000) + '-'}));
    QVERIFY2(log.contains(verifiedLine(file)), qPrintable(context));
    QVERIFY2(log.contains(QStringLiteral("updater script missing")), qPrintable(context));
    for (int i = 0; i < 2; ++i) QVERIFY2(gaps.at(i) >= 0 && gaps.at(i) < 300, qPrintable(context));
}

// 下载测试会创建进度框，需要 QApplication。没有指定平台时用 offscreen，不在桌面上弹窗。
int main(int argc, char *argv[])
{
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    UpdateManifestTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_update.moc"
