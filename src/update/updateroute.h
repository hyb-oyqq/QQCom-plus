#ifndef UPDATEROUTE_H
#define UPDATEROUTE_H

#include <QList>
#include <QString>
#include <QStringList>
#include <QUrl>

// 更新线路规则：决定清单和安装包走直连还是 GitHub 镜像前缀。
// 只做地址计算，不碰网络，供更新服务、设置窗口和测试共用。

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

#endif // UPDATEROUTE_H
