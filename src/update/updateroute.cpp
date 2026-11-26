#include "updateroute.h"

#include "updatemanifest.h"

#include <QCoreApplication>
#include <QStringList>

UpdateLine updateLineFromKey(const QString &key)
{
    if (key == QLatin1String("mirror")) return UpdateLine::Mirror;
    if (key == QLatin1String("direct")) return UpdateLine::Direct;
    return UpdateLine::Auto;
}

QString updateLineKey(UpdateLine line)
{
    switch (line) {
    case UpdateLine::Mirror: return QStringLiteral("mirror");
    case UpdateLine::Direct: return QStringLiteral("direct");
    case UpdateLine::Auto: break;
    }
    return QStringLiteral("auto");
}

QList<MirrorPreset> builtinMirrors()
{
    // 2026-11-20 实测：清单正文含 "product": "QQCom-plus"，
    // v2.0.0 安装包最终 200 且 Content-Length 为 31785713。gh.llkk.cc 当时超时，未收录。
    return {
        {QStringLiteral("gh-proxy.com"), QStringLiteral("https://gh-proxy.com/")},
        {QStringLiteral("ghfast.top"), QStringLiteral("https://ghfast.top/")},
        {QStringLiteral("ghproxy.net"), QStringLiteral("https://ghproxy.net/")},
    };
}

QString normalizeMirrorPrefix(const QString &input)
{
    QString prefix = input.trimmed();
    if (prefix.isEmpty()) return QString();
    if (!prefix.endsWith(QLatin1Char('/'))) prefix += QLatin1Char('/');
    const QUrl url(prefix, QUrl::StrictMode);
    if (!url.isValid() || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment())
        return QString();
    if (!isAllowedUpdateUrl(url)) return QString();
    return prefix;
}

QUrl applyMirror(const QString &prefix, const QUrl &url)
{
    if (prefix.isEmpty()) return url;
    return QUrl(prefix + url.toString(QUrl::FullyEncoded));
}

QString mirrorDisplayName(const QString &prefix)
{
    return QUrl(prefix).host();
}

UpdateSources UpdateSources::direct(const QUrl &manifest)
{
    UpdateSources sources;
    sources.manifest = manifest;
    return sources;
}

UpdateSources resolveUpdateSources(UpdateLine line, const QString &mirrorPrefix)
{
    const QUrl direct{QString::fromLatin1(DirectManifestUrl)};
    const QString prefix = normalizeMirrorPrefix(mirrorPrefix);
    if (prefix.isEmpty() || line == UpdateLine::Direct)
        return UpdateSources::direct(direct);

    const QUrl mirroredRaw = applyMirror(prefix, QUrl(QString::fromLatin1(RawManifestUrl)));
    UpdateSources sources;
    sources.mirrorPrefix = prefix;
    if (line == UpdateLine::Mirror) {
        sources.manifest = mirroredRaw;
        sources.manifestViaMirror = true;
    } else {
        sources.manifest = direct;
        sources.fallbackManifest = mirroredRaw;
    }
    return sources;
}

QString packagePrefixForAttempt(const UpdateSources &sources, bool manifestViaMirror, int attempt)
{
    if (sources.mirrorPrefix.isEmpty()) return QString();
    if (manifestViaMirror) return sources.mirrorPrefix;
    if (attempt >= 2 && !sources.fallbackManifest.isEmpty()) return sources.mirrorPrefix;
    return QString();
}

QStringList autoDownloadPrefixes(const QString &mirrorPrefix, int directMs, int mirrorMs, int attempts)
{
    QStringList order;
    if (attempts <= 0) return order;
    if (mirrorPrefix.isEmpty()) {
        for (int i = 0; i < attempts; ++i) order << QString();
        return order;
    }
    const bool directOk = directMs >= 0;
    const bool mirrorOk = mirrorMs >= 0;
    const QString direct;
    for (int i = 0; i < attempts; ++i) {
        bool useMirror;
        if (directOk == mirrorOk) {
            // 都可用：快的先，相等直连先；都不可用：直连先。之后逐次交替。
            const bool mirrorFirst = directOk && mirrorMs < directMs;
            useMirror = mirrorFirst ? (i % 2 == 0) : (i % 2 == 1);
        } else {
            // 只有一边可用：每 4 次里前 3 次用它，第 4 次试另一边。
            const bool other = i % 4 == 3;
            useMirror = mirrorOk != other;
        }
        order << (useMirror ? mirrorPrefix : direct);
    }
    return order;
}

QString updatePromptDetails(bool manifestViaMirror, const QString &mirrorPrefix, const QString &notesUrl)
{
    QStringList lines;
    // 翻译上下文沿用 UpdateService：这句原先在那里，状态栏也用同一句。
    if (manifestViaMirror)
        lines << QCoreApplication::translate("UpdateService", "更新信息来自镜像 %1").arg(mirrorDisplayName(mirrorPrefix));
    if (isHttpsUrl(QUrl(notesUrl))) lines << notesUrl;
    return lines.join(QLatin1Char('\n'));
}

namespace {

constexpr char ProxyModeKey[] = "update/proxyMode";
constexpr char ProxyTypeKey[] = "update/proxyType";
constexpr char ProxyHostKey[] = "update/proxyHost";
constexpr char ProxyPortKey[] = "update/proxyPort";

bool isProxyPort(int port) { return port >= 1 && port <= 65535; }

// 裸主机：主机名、IPv4 或不带方括号的 IPv6 字面量。带 ://、带 /、带方括号，或恰好一个冒号
// （host:port 写法）的都不是；两个以上的冒号按 IPv6 放行。
bool isBareProxyHost(const QString &host)
{
    if (host.isEmpty() || host.contains(QLatin1String("://")) || host.contains(QLatin1Char('/'))
        || host.contains(QLatin1Char('[')) || host.contains(QLatin1Char(']')))
        return false;
    return host.count(QLatin1Char(':')) != 1;
}

} // namespace

bool UpdateProxy::isComplete() const
{
    return mode != Mode::Custom || (isBareProxyHost(host.trimmed()) && isProxyPort(port));
}

UpdateProxy proxyForUpdateSource(const UpdateProxy &configured, bool loopbackSelfTest)
{
    if (!loopbackSelfTest) return configured;
    UpdateProxy none;
    none.mode = UpdateProxy::Mode::None;
    return none;
}

bool UpdateProxy::operator==(const UpdateProxy &other) const
{
    return mode == other.mode && type == other.type && host == other.host && port == other.port;
}

UpdateProxy readUpdateProxy(const std::function<QVariant(const QString &key)> &value)
{
    UpdateProxy proxy;
    const QString mode = value(QString::fromLatin1(ProxyModeKey)).toString();
    if (mode == QLatin1String("none")) proxy.mode = UpdateProxy::Mode::None;
    else if (mode == QLatin1String("custom")) proxy.mode = UpdateProxy::Mode::Custom;
    if (value(QString::fromLatin1(ProxyTypeKey)).toString() == QLatin1String("socks5"))
        proxy.type = UpdateProxy::Type::Socks5;
    proxy.host = value(QString::fromLatin1(ProxyHostKey)).toString().trimmed();
    bool ok = false;
    const int port = value(QString::fromLatin1(ProxyPortKey)).toInt(&ok);
    proxy.port = ok && isProxyPort(port) ? port : 0;
    return proxy;
}

void writeUpdateProxy(const UpdateProxy &proxy,
                      const std::function<void(const QString &key, const QVariant &value)> &setValue)
{
    const char *mode = proxy.mode == UpdateProxy::Mode::None     ? "none"
                       : proxy.mode == UpdateProxy::Mode::Custom ? "custom"
                                                                 : "system";
    setValue(QString::fromLatin1(ProxyModeKey), QString::fromLatin1(mode));
    setValue(QString::fromLatin1(ProxyTypeKey),
             proxy.type == UpdateProxy::Type::Socks5 ? QStringLiteral("socks5") : QStringLiteral("http"));
    setValue(QString::fromLatin1(ProxyHostKey), proxy.host.trimmed());
    setValue(QString::fromLatin1(ProxyPortKey), isProxyPort(proxy.port) ? proxy.port : 0);
}
