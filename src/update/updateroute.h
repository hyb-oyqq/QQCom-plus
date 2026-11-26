#ifndef UPDATEROUTE_H
#define UPDATEROUTE_H

#include <QList>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariant>

#include <functional>

// 更新线路规则：决定清单和安装包走直连还是 GitHub 镜像前缀；另有更新请求用的网络代理设置。
// 只做地址计算与设置读写，不碰网络，供更新服务、设置窗口和测试共用。

enum class UpdateLine { Auto, Mirror, Direct };

UpdateLine updateLineFromKey(const QString &key); // 未知值一律按自动处理
QString updateLineKey(UpdateLine line);

struct MirrorPreset {
    QString label;
    QString prefix;
};

// 经实测清单与安装包都能取到的预置镜像，按速度排序，首项是默认值。
QList<MirrorPreset> builtinMirrors();

// 去首尾空白并补末尾 "/"。前缀不能带用户信息、查询或片段，且须是允许的更新地址
// （HTTPS，或当前激活的测试回环源）；不合格返回空串。
QString normalizeMirrorPrefix(const QString &input);

// 镜像的用法是把原始地址整个接在前缀后面。前缀为空时原样返回。
QUrl applyMirror(const QString &prefix, const QUrl &url);

QString mirrorDisplayName(const QString &prefix);

inline constexpr char DirectManifestUrl[] =
    "https://api.github.com/repos/hyb-oyqq/QQCom-plus/contents/ota/stable.json?ref=master";
inline constexpr char RawManifestUrl[] =
    "https://raw.githubusercontent.com/hyb-oyqq/QQCom-plus/master/ota/stable.json";

struct UpdateSources {
    QUrl manifest;
    bool manifestViaMirror = false;
    QUrl fallbackManifest; // 仅自动线路：直连失败后改用镜像
    QString mirrorPrefix;  // 已规范化；为空表示本次不使用镜像

    static UpdateSources direct(const QUrl &manifest);
};

// 前缀经规范化后为空（手改配置写坏）时，任何线路都退回直连。
UpdateSources resolveUpdateSources(UpdateLine line, const QString &mirrorPrefix);

// 安装包前缀跟随清单的取得方式：清单走镜像，安装包也走镜像；
// 清单直连时第 1 次直连，之后只有存在回退清单才换镜像。
QString packagePrefixForAttempt(const UpdateSources &sources, bool manifestViaMirror, int attempt);

// 自动线路下载前测速后的安装包前缀顺序，长度为 attempts，直连用空串。ms < 0 表示该源不可用。
// 两边都可用：快的先（相等时直连先），之后交替；只有一边可用：前 3 次用它，第 4 次试另一边；
// 都不可用：直连、镜像交替。mirrorPrefix 为空时全部直连。
QStringList autoDownloadPrefixes(const QString &mirrorPrefix, int directMs, int mirrorMs, int attempts);

// 「发现新版本」确认框的补充说明：清单经镜像取得时先写明来源镜像，再附说明页地址。
// 说明页地址来自清单，清单可能经镜像转发，只在是 HTTPS 地址时显示。没有可写的内容时返回空串。
QString updatePromptDetails(bool manifestViaMirror, const QString &mirrorPrefix, const QString &notesUrl);

// 更新请求（检查、测速、下载）用的网络代理，与端点通信无关。
// 使用系统代理是默认值；不使用代理时一律直连；自定义时一律经该代理，连不上就失败，不改为直连。
struct UpdateProxy {
    enum class Mode { System, None, Custom };
    enum class Type { Http, Socks5 };
    Mode mode = Mode::System;
    Type type = Type::Http;
    QString host;  // 去首尾空白
    int port = 0;  // 1–65535；0 表示未填

    // 自定义代理须填了裸主机地址（主机名、IPv4、不带方括号的 IPv6；带 ://、/、方括号或 host:port 写法的不算）
    // 和 1–65535 的端口；其余模式不看这两项，恒为真。
    bool isComplete() const;
    bool operator==(const UpdateProxy &other) const;
    bool operator!=(const UpdateProxy &other) const { return !(*this == other); }
};
Q_DECLARE_METATYPE(UpdateProxy)

// 回环自测来源（--local-update-source）是本机自测，不是真正的更新请求：不管偏好里配了什么，一律不经代理。
// 其他来源（含 QQCOM_OTA_MANIFEST_URL）照设置。
UpdateProxy proxyForUpdateSource(const UpdateProxy &configured, bool loopbackSelfTest);

// 偏好键 update/proxyMode（system / none / custom）、update/proxyType（http / socks5）、
// update/proxyHost、update/proxyPort 的读写。value 按键取存的值，没存时返回无效 QVariant。
// 未知模式按使用系统代理，未知类型按 HTTP，地址去首尾空白，端口不是 1–65535 的整数按未填（0）。
UpdateProxy readUpdateProxy(const std::function<QVariant(const QString &key)> &value);
// 四个键一起写，空端口写 0。
void writeUpdateProxy(const UpdateProxy &proxy,
                      const std::function<void(const QString &key, const QVariant &value)> &setValue);

#endif // UPDATEROUTE_H
