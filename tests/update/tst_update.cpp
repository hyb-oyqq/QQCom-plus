#include "updatemanifest.h"
#include "updateroute.h"

#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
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

} // namespace

class UpdateManifestTest final : public QObject
{
    Q_OBJECT

private slots:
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
};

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

QTEST_GUILESS_MAIN(UpdateManifestTest)
#include "tst_update.moc"
