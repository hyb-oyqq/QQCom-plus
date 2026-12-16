#ifndef BACKGROUNDIMAGE_H
#define BACKGROUNDIMAGE_H

#include "ui/appearance/appearancesettings.h"

#include <QImage>
#include <QSize>
#include <QString>

// 背景图的读取、导入、按填充方式铺放与模糊。全是无状态的纯函数：
// 缓存（按尺寸缓存铺放与模糊结果）由使用方负责，这里只保证结果正确。
namespace BackgroundImage {

// 导入时长边的上限；更大的图按比例缩到它。
constexpr int MaxLongEdge = 3840;

// 复制后的背景图所在目录：配置目录下的 backgrounds；设了 QQCOM_TEST_PREFERENCES 时是那份配置文件旁边的 backgrounds。
QString directory();

// path 是否已经在 directory() 里（即已是复制过的背景图，不必再导入）。不检查文件是否存在。
bool isStored(const QString &path);

// 读图（按 EXIF 方向转正，GIF 只取第一帧）。失败返回空图，并把原因写进 *error（可为空指针）。
QImage load(const QString &path, QString *error);

// 把 source 复制成 targetDir 下的 background-<时间戳>.png|jpg（有 alpha 存 PNG，否则 JPG 质量 90），
// 长边超过 MaxLongEdge 时按比例缩小；目录不存在则创建。成功返回复制后的绝对路径，失败返回空串并写 *error。
QString import(const QString &source, const QString &targetDir, QString *error);

// 删除 targetDir 里本程序写过的 background-* 文件，但保留 keepPath 与不是本程序命名的文件。
void removeUnused(const QString &targetDir, const QString &keepPath);

// 把 source 按 fill 铺到 target 大小的画布上；结果为 target 尺寸、Format_ARGB32_Premultiplied，
// 没有被图片盖住的地方完全透明。
QImage render(const QImage &source, const QSize &target, Appearance::Fill fill);

// 模糊：先按 1/4 平滑缩小，做 3 遍半径 max(1, radius/4) 的水平+竖直盒式模糊，再平滑放大回原尺寸。
// radius <= 0 原样返回；其余情况返回与 source 同尺寸的 Format_ARGB32_Premultiplied。
QImage blur(const QImage &source, int radius);

// 玻璃调整：亮度 brightness（-50..50）按 mix(像素, 白, b/100)（b<0 时 mix(像素, 黑, -b/100)），
// 再按 Rec.709 亮度 Y 做饱和度 saturation（0..200）：Y + (C - Y) * s/100，结果夹到 0..255。
// 在非预乘的 RGB 上计算，alpha 不变。brightness 为 0 且 saturation 为 100 时原样返回 image（不拷贝）；
// 其余情况返回与 image 同尺寸的 Format_ARGB32_Premultiplied。
QImage adjustGlass(const QImage &image, int brightness, int saturation);

} // namespace BackgroundImage

#endif // BACKGROUNDIMAGE_H
