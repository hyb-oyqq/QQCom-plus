#include "ui/appearance/backgroundimage.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QPainter>
#include <QRegularExpression>
#include <QStandardPaths>

#include <algorithm>
#include <vector>

namespace BackgroundImage {

namespace {

QString readFailure()
{
    return QStringLiteral("无法读取这张图片。");
}

QString saveFailure()
{
    return QStringLiteral("无法保存这张图片。");
}

// 本程序写出的文件名：background-<17 位时间戳>[-序号].png|jpg。removeUnused 只认这一种。
const QRegularExpression &ownFileName()
{
    static const QRegularExpression pattern(
        QStringLiteral("^background-\\d{17}(-\\d+)?\\.(png|jpg)$"));
    return pattern;
}

QImage readImage(const QString &path)
{
    QImageReader reader(path);
    reader.setAutoTransform(true);
    return reader.read();
}

// 在 targetDir 里挑一个还没人用的名字：同一毫秒内两次导入时在扩展名前补 -1、-2……
QString freshPath(const QString &targetDir, const QString &extension)
{
    const QString stem = QStringLiteral("background-")
        + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMddHHmmsszzz"));
    const QDir dir(targetDir);
    QString path = dir.absoluteFilePath(stem + QLatin1Char('.') + extension);
    for (int suffix = 1; QFileInfo::exists(path); ++suffix)
        path = dir.absoluteFilePath(QStringLiteral("%1-%2.%3").arg(stem).arg(suffix).arg(extension));
    return path;
}

// 一行（或一列）4 通道数据的盒式模糊：每个点取 [i-r, i+r] 与图像范围的交集求平均，
// 边缘不会因为窗口越界而发暗。data 是 n 个像素 × 4 通道的连续数组，原地处理。
void boxBlurLine(std::vector<int> &data, std::vector<long long> &prefix, int n, int radius)
{
    prefix[0] = prefix[1] = prefix[2] = prefix[3] = 0;
    for (int i = 0; i < n; ++i)
        for (int c = 0; c < 4; ++c)
            prefix[(i + 1) * 4 + c] = prefix[i * 4 + c] + data[i * 4 + c];
    for (int i = 0; i < n; ++i) {
        const int lo = std::max(0, i - radius);
        const int hi = std::min(n - 1, i + radius);
        const long long count = hi - lo + 1;
        for (int c = 0; c < 4; ++c) {
            const long long sum = prefix[(hi + 1) * 4 + c] - prefix[lo * 4 + c];
            data[i * 4 + c] = static_cast<int>((sum + count / 2) / count);
        }
    }
}

// 对 Format_ARGB32_Premultiplied 图做一遍水平 + 竖直盒式模糊。
void boxBlurPass(QImage &image, int radius)
{
    const int width = image.width();
    const int height = image.height();
    std::vector<int> line(static_cast<size_t>(std::max(width, height)) * 4);
    std::vector<long long> prefix((static_cast<size_t>(std::max(width, height)) + 1) * 4);

    for (int y = 0; y < height; ++y) {
        uchar *row = image.scanLine(y);
        for (int i = 0; i < width * 4; ++i)
            line[i] = row[i];
        boxBlurLine(line, prefix, width, radius);
        for (int i = 0; i < width * 4; ++i)
            row[i] = static_cast<uchar>(line[i]);
    }
    for (int x = 0; x < width; ++x) {
        for (int y = 0; y < height; ++y) {
            const uchar *pixel = image.constScanLine(y) + x * 4;
            for (int c = 0; c < 4; ++c)
                line[y * 4 + c] = pixel[c];
        }
        boxBlurLine(line, prefix, height, radius);
        for (int y = 0; y < height; ++y) {
            uchar *pixel = image.scanLine(y) + x * 4;
            for (int c = 0; c < 4; ++c)
                pixel[c] = static_cast<uchar>(line[y * 4 + c]);
        }
    }
}

} // namespace

QString directory()
{
    // 自测和压测用 QQCOM_TEST_PREFERENCES 把窗口指到独立的配置文件时，背景图跟着放在那份文件旁边：
    // 确定换图会清掉目录里不再被引用的旧图，不能清到日常配置的目录里去。
    const QString testPreferences = qEnvironmentVariable("QQCOM_TEST_PREFERENCES");
    if (!testPreferences.isEmpty())
        return QFileInfo(testPreferences).absolutePath() + QStringLiteral("/backgrounds");
    return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
        + QStringLiteral("/backgrounds");
}

bool isStored(const QString &path)
{
    if (path.isEmpty())
        return false;
    // QFileInfo 比较在目录存在时取规范路径，Windows 上不分大小写、不受斜杠写法影响。
    return QFileInfo(QFileInfo(path).absolutePath()) == QFileInfo(directory());
}

QImage load(const QString &path, QString *error)
{
    const QImage image = readImage(path);
    if (image.isNull() && error)
        *error = readFailure();
    return image;
}

QString import(const QString &source, const QString &targetDir, QString *error)
{
    QImage image = readImage(source);
    if (image.isNull()) {
        if (error)
            *error = readFailure();
        return {};
    }
    if (std::max(image.width(), image.height()) > MaxLongEdge) {
        const QSize limit(MaxLongEdge, MaxLongEdge);
        image = image.scaled(limit, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }

    if (!QDir().mkpath(targetDir)) {
        if (error)
            *error = saveFailure();
        return {};
    }
    const bool hasAlpha = image.hasAlphaChannel();
    const QString path = freshPath(targetDir, hasAlpha ? QStringLiteral("png") : QStringLiteral("jpg"));
    const bool saved = hasAlpha ? image.save(path, "PNG") : image.save(path, "JPG", 90);
    if (!saved) {
        QFile::remove(path); // 写到一半失败时不留残缺文件
        if (error)
            *error = saveFailure();
        return {};
    }
    return path;
}

void removeUnused(const QString &targetDir, const QString &keepPath)
{
    const QFileInfo keep(keepPath);
    const QFileInfoList files = QDir(targetDir).entryInfoList(QDir::Files);
    for (const QFileInfo &file : files) {
        if (!ownFileName().match(file.fileName()).hasMatch())
            continue;
        if (!keepPath.isEmpty() && file == keep)
            continue;
        QFile::remove(file.absoluteFilePath());
    }
}

QImage render(const QImage &source, const QSize &target, Appearance::Fill fill)
{
    if (target.isEmpty())
        return {};
    QImage result(target, QImage::Format_ARGB32_Premultiplied);
    result.fill(Qt::transparent);
    if (source.isNull() || source.size().isEmpty())
        return result;

    const QImage image = source.format() == QImage::Format_ARGB32_Premultiplied
        ? source
        : source.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    QPainter painter(&result);
    painter.setCompositionMode(QPainter::CompositionMode_Source); // 画布本来就是透明的，直接拷贝即可

    const auto drawCentered = [&](const QImage &scaled) {
        painter.drawImage((target.width() - scaled.width()) / 2, (target.height() - scaled.height()) / 2,
            scaled);
    };
    const auto scaledBy = [&](double factor, bool coverTarget) {
        QSize size(std::max(1, qRound(image.width() * factor)), std::max(1, qRound(image.height() * factor)));
        if (coverTarget) // 取整不能让图比目标小一个像素，否则会露出一条透明边
            size = size.expandedTo(target);
        return image.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    };

    switch (fill) {
    case Appearance::Fill::Cover: {
        const double factor = std::max(double(target.width()) / image.width(),
            double(target.height()) / image.height());
        drawCentered(scaledBy(factor, true));
        break;
    }
    case Appearance::Fill::Contain: {
        const double factor = std::min(double(target.width()) / image.width(),
            double(target.height()) / image.height());
        drawCentered(scaledBy(factor, false));
        break;
    }
    case Appearance::Fill::Stretch:
        painter.drawImage(0, 0, image.scaled(target, Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
        break;
    case Appearance::Fill::Tile:
        // 一次纹理填充（画刷原点在左上角）：逐块 drawImage 时很小的图在 4K 上要画几百万次。
        painter.setBrushOrigin(0, 0);
        painter.fillRect(QRect(QPoint(0, 0), target), QBrush(image));
        break;
    case Appearance::Fill::Center:
        drawCentered(image);
        break;
    }
    return result;
}

QImage blur(const QImage &source, int radius)
{
    if (radius <= 0 || source.isNull())
        return source;

    const QSize originalSize = source.size();
    const QSize smallSize(std::max(1, originalSize.width() / 4), std::max(1, originalSize.height() / 4));
    QImage small = source.scaled(smallSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                       .convertToFormat(QImage::Format_ARGB32_Premultiplied);
    const int boxRadius = std::max(1, radius / 4);
    for (int pass = 0; pass < 3; ++pass)
        boxBlurPass(small, boxRadius);
    return small.scaled(originalSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
        .convertToFormat(QImage::Format_ARGB32_Premultiplied);
}

QImage adjustGlass(const QImage &image, int brightness, int saturation)
{
    if (image.isNull() || (brightness == 0 && saturation == 100))
        return image;

    QImage result = image.convertToFormat(QImage::Format_ARGB32);
    const float lift = brightness > 0 ? brightness / 100.0f : 0.0f;
    const float darken = brightness < 0 ? 1.0f + brightness / 100.0f : 1.0f;
    const float gain = saturation / 100.0f;
    const auto clampByte = [](float value) { return value < 0.0f ? 0 : value > 255.0f ? 255 : int(value + 0.5f); };
    const int width = result.width();
    for (int y = 0; y < result.height(); ++y) {
        QRgb *line = reinterpret_cast<QRgb *>(result.scanLine(y));
        for (int x = 0; x < width; ++x) {
            const QRgb pixel = line[x];
            float red = qRed(pixel);
            float green = qGreen(pixel);
            float blue = qBlue(pixel);
            // 亮度：向白（b>0）或向黑（b<0）混合。
            red = red * darken + (255.0f - red) * lift;
            green = green * darken + (255.0f - green) * lift;
            blue = blue * darken + (255.0f - blue) * lift;
            // 饱和度：围绕 Rec.709 亮度缩放。
            const float luma = 0.2126f * red + 0.7152f * green + 0.0722f * blue;
            red = luma + (red - luma) * gain;
            green = luma + (green - luma) * gain;
            blue = luma + (blue - luma) * gain;
            line[x] = qRgba(clampByte(red), clampByte(green), clampByte(blue), qAlpha(pixel));
        }
    }
    return result.convertToFormat(QImage::Format_ARGB32_Premultiplied);
}

} // namespace BackgroundImage
