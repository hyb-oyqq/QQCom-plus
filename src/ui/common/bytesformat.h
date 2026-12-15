#ifndef BYTESFORMAT_H
#define BYTESFORMAT_H

#include <QObject>
#include <QString>

// 按量级格式化速率和日志大小：GB 两位小数、KB/MB 一位小数、B 保持整数。
// 状态栏的累计字节数固定用整数 B，不经过这里换算。
inline QString formatBytes(qint64 bytes)
{
    if (bytes >= 1024LL * 1024 * 1024)
        return QString::number(double(bytes) / (1024.0 * 1024.0 * 1024.0), 'f', 2) + QObject::tr(" GB");
    if (bytes >= 1024 * 1024)
        return QString::number(double(bytes) / (1024.0 * 1024.0), 'f', 1) + QObject::tr(" MB");
    if (bytes >= 1024)
        return QString::number(double(bytes) / 1024.0, 'f', 1) + QObject::tr(" KB");
    return QString::number(bytes) + QObject::tr(" B");
}

#endif
