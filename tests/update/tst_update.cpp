#include "updatemanifest.h"
#include "updateroute.h"
#include "updateservice.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProgressDialog>
#include <QRegularExpression>
#include <QPushButton>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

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
    QStringList requestedPaths() const { return m_paths; }
    void clearRequests() { m_paths.clear(); }

private:
    struct Response {
        int status;
        QByteArray body;
        int delayMs;
        qint64 declaredLength = -1;
        bool holdOpen = false;
    };

    void serve(QTcpSocket *socket)
    {
        connect(socket, &QTcpSocket::readyRead, socket, [this, socket] {
            const QByteArray data = socket->property("request").toByteArray() + socket->readAll();
            socket->setProperty("request", data);
            if (!data.contains("\r\n\r\n") || socket->property("served").toBool()) return;
            socket->setProperty("served", true);
            const QList<QByteArray> parts = data.left(data.indexOf("\r\n")).split(' ');
            const QString path = parts.size() >= 2 ? QString::fromLatin1(parts.at(1)) : QString();
            m_paths << path;
            Response response{404, {}, 0};
            int bestLength = -1;
            for (auto it = m_routes.constBegin(); it != m_routes.constEnd(); ++it) {
                if (path.startsWith(it.key()) && it.key().size() > bestLength) {
                    bestLength = it.key().size();
                    response = it.value();
                }
            }
            const qint64 length = response.declaredLength >= 0 ? response.declaredLength : response.body.size();
            const QByteArray reply = "HTTP/1.1 " + QByteArray::number(response.status) + " X\r\n"
                                     "Content-Length: " + QByteArray::number(length)
                                     + "\r\nConnection: close\r\n\r\n" + response.body;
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
    QStringList m_paths;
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

private:
    QTemporaryDir m_logDir;
};

void UpdateManifestTest::initTestCase()
{
    // 更新日志写到临时目录，不污染 %TEMP%\QQCom-plus-update。
    QVERIFY(m_logDir.isValid());
    qputenv("QQCOM_UPDATE_LOG", m_logDir.filePath(QStringLiteral("update.log")).toUtf8());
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
    service.checkForUpdates({QUrl(origin + QStringLiteral("direct/stable.json")), false, mirrorManifest, p});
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
    service.checkForUpdates({QUrl(origin + QStringLiteral("direct/stable.json")), false, mirrorManifest, p});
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
    service.checkForUpdates({QUrl(origin + QStringLiteral("direct/stable.json")), false, mirrorManifest, p});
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
    service.probeSources({slow, bad, fast}, 5000);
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
    service.probeSources({hang}, 400);
    service.probeSources({fast}, 5000);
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
    service.probeSources({hang}, 400);
    QVERIFY(finished.wait(15000));
    QCOMPARE(probed.count(), 1);
    QVERIFY(!probed.first().at(1).toBool());
    QCOMPARE(probed.first().at(3).toString(), QStringLiteral("连接超时"));
    QVERIFY(clock.elapsed() >= 300 && clock.elapsed() < 4000);

    // 无效前缀：不发请求，直接报「地址无效」。
    probed.clear();
    finished.clear();
    service.probeSources({QStringLiteral("http://example.com/")}, 5000);
    QVERIFY(finished.count() == 1 || finished.wait(15000));
    QCOMPARE(probed.count(), 1);
    QCOMPARE(probed.first().at(3).toString(), QStringLiteral("地址无效"));
    clearLoopbackUpdateOrigin();
}

namespace {

QJsonObject newerManifestOverrides(const QString &packageUrl)
{
    return {{QStringLiteral("version"), QStringLiteral("0.3.0")},
            {QStringLiteral("download"), downloadObject({{QStringLiteral("url"), packageUrl}})}};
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
    service.checkForUpdates({QUrl(origin + QStringLiteral("direct/stable.json")), false, mirrorManifest, p});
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
        service.checkForUpdates(sources);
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
    service.checkForUpdates({QUrl(origin + QStringLiteral("direct/stable.json")), false, mirrorManifest, p});
    QVERIFY(done.wait(15000));
    QTest::qWait(500); // 测速进行中
    cancelDownloadDialog();
    QTest::qWait(3800); // 越过原本的 3 秒测速超时
    QVERIFY(firstPackagePath(server.requestedPaths()).isEmpty());
    // 取消后服务可以再次检查更新（不再处于忙碌状态）。
    QSignalSpy again(&service, &UpdateService::checkCompleted);
    service.checkForUpdates({QUrl(origin + QStringLiteral("direct/stable.json")), false, mirrorManifest, p});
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
    service.probeSources({slowA, slowB}, 5000);
    service.checkForUpdates({QUrl(origin + QStringLiteral("direct/stable.json")), false, mirrorManifest, p});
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
    service.checkForUpdates({QUrl(origin + QStringLiteral("direct/stable.json")), false, mirrorManifest, p});
    QVERIFY(done.wait(15000));
    QElapsedTimer clock;
    clock.start();
    QTest::qWait(500); // 下载前测速进行中：直连不应答，镜像已应答
    service.probeSources({fast}, 5000);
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

} // namespace

void UpdateManifestTest::stalledDownloadLogsStall()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    setLoopbackUpdateOrigin(QUrl(server.origin()));
    const QString origin = server.origin();
    server.route(QStringLiteral("/direct/"), 200,
                 manifestJson(newerManifestOverrides(origin + QStringLiteral("dl/pkg.zip"))));
    // 声明 1 MB，只发 256 KB 就不再发：10 秒没有新字节会被判为卡住。
    server.routeStall(QStringLiteral("/dl/"), 1024 * 1024, QByteArray(256 * 1024, 'x'));

    const qint64 logStart = updateLogSize();
    UpdateService service(QStringLiteral("0.2.0"));
    service.setAcceptUpdatesWithoutPrompt(true);
    QSignalSpy done(&service, &UpdateService::checkCompleted);
    service.checkForUpdates(UpdateSources::direct(QUrl(origin + QStringLiteral("direct/stable.json"))));
    QVERIFY(done.wait(15000));
    QTRY_VERIFY_WITH_TIMEOUT(updateLogSince(logStart).contains(QStringLiteral("retry 2/4 after")), 25000);
    cancelDownloadDialog();
    const QString log = updateLogSince(logStart);
    QVERIFY2(log.contains(QStringLiteral("stall abort")), qPrintable(log));
    QVERIFY2(log.contains(QStringLiteral("retry 2/4 after stall")), qPrintable(log));
    QVERIFY2(!log.contains(QStringLiteral("retry 2/4 after error")), qPrintable(log));
    QVERIFY2(log.contains(QStringLiteral("stalled qt")), qPrintable(log));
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
    service.checkForUpdates(UpdateSources::direct(QUrl(origin + QStringLiteral("direct/stable.json"))));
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
    service.checkForUpdates(UpdateSources::direct(QUrl(origin + QStringLiteral("direct/stable.json"))));
    QVERIFY(done.wait(15000));
    const QStringList lines = updateLogSince(logStart).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QVERIFY(lines.size() >= 2);
    const QRegularExpression stamp(
        QStringLiteral(R"(^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{3}(Z|[+-]\d{2}:\d{2}) \S)"));
    for (const QString &line : lines) QVERIFY2(stamp.match(line).hasMatch(), qPrintable(line));
    clearLoopbackUpdateOrigin();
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
