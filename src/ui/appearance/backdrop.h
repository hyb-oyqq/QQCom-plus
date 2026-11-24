#ifndef BACKDROP_H
#define BACKDROP_H

#include "ui/appearance/appearancesettings.h"

#include <QImage>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QRect>
#include <QSize>

class QPainter;
class QTimer;
class QWidget;

// 背景图的运行时状态：读进来的原图、按宿主尺寸铺好的图和它的模糊版（各缓存一份），
// 以及盖在图上的「玻璃面板」名单。画在哪里、画哪几块由宿主决定（主窗口画整窗与端口栏，
// 监视面板画数据区）；这里只保证同一尺寸、同一铺法只铺一次图、只模糊一次。
//
// 没有图时什么都不做：不建缓存，也不在面板上装事件过滤器。
class Backdrop : public QObject
{
    Q_OBJECT
public:
    struct GlassPanel {
        QPointer<QWidget> widget;
        int radius = 0;
    };

    explicit Backdrop(QObject *parent = nullptr);

    // 换一套外观设置。背景图路径变了才重新读图，读不出来按无图处理；铺法或铺在哪里变了丢掉
    // 两份缓存，模糊强度、玻璃亮度或饱和度变了只丢模糊图；面板不透明度只是样式表的 alpha，不碰缓存。有图时给登记过的面板装上过滤器，没图时拆掉。
    void setSettings(const Appearance::Settings &settings);
    const Appearance::Settings &settings() const { return m_settings; }
    bool hasImage() const { return !m_image.isNull(); }
    QImage image() const { return m_image; }

    // 把按 hostSize 与当前铺法铺好的整幅图（blurred 时取模糊版）里 targetInHost 那一块，
    // 画到 painter 当前坐标系的 targetInHost 位置。按 painter 设备的像素比铺图，高 DPI 下不再放大。
    // 缓存键是 (hostSize, 像素比, 铺法)，模糊版再加上模糊强度、玻璃亮度与饱和度；同键不重算。没有图时直接返回。
    //
    // 尺寸变了（拖窗口边缘时每一帧都是新尺寸）而手里有别的尺寸的缓存：先把旧图按比例拉伸顶上，
    // 并开一个约 120 ms 的单次计时，等的尺寸再变才重新计时（同一尺寸反复重画不往后推）；
    // 到点后按最终尺寸重铺（和模糊）一次，再发 changed() 让宿主重画清晰图。还没有任何缓存
    // （第一次画）时当场铺。
    void paint(QPainter &painter, const QRect &targetInHost, const QSize &hostSize, bool blurred);
    // 立即按最后一次请求的尺寸重铺（计时到点时调用；测试也用它跳过等待）。没有等待中的尺寸时不做事。
    void settleNow();

    // 登记一块盖在图上的面板（radius 是它的圆角）。面板移动、改尺寸、显隐或换父对象时发
    // panelsChanged()，宿主据此重画。过滤器只在有图时装着。
    void addGlassPanel(QWidget *panel, int radius);
    const QList<GlassPanel> &glassPanels() const { return m_panels; }
    // 面板上是否装着过滤器（只读诊断，测试用）。
    bool tracking() const { return m_tracking; }
    // 实际铺图（BackgroundImage::render）的次数（只读诊断，测试用来确认缓存生效）。
    int renderCount() const { return m_renderCount; }
    // 实际生成模糊图（含亮度与饱和度调整）的次数（只读诊断，测试用）。
    int blurCount() const { return m_blurCount; }

signals:
    // 外观设置变了（图、铺法、效果、强度等），或缩放停住后按新尺寸重铺好了：宿主应重画。
    void changed();
    // 某块玻璃面板的几何或显隐变了。
    void panelsChanged();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void setTracking(bool on);
    void dropCaches();
    void cancelSettle();
    void scheduleSettle(const QSize &pixelSize, qreal ratio, bool blurred);
    const QImage &rendered(const QSize &pixelSize, qreal ratio);
    const QImage &blurredImage(const QSize &pixelSize, qreal ratio);

    Appearance::Settings m_settings;
    QImage m_image;
    // 铺好的图：按设备像素尺寸铺，带像素比。
    QImage m_render;
    QSize m_renderSize;
    qreal m_renderRatio = 0;
    // 模糊图：由同一份铺好的图模糊而来，另记模糊强度、玻璃亮度与饱和度。
    QImage m_blurred;
    QSize m_blurredSize;
    qreal m_blurredRatio = 0;
    int m_blurredRadius = -1;
    int m_blurredBrightness = 0;
    int m_blurredSaturation = 100;
    // 缩放中等着重铺的尺寸（无效表示没有在等）；blurred 表示模糊图也要跟着重算。
    // 计时器第一次需要时才建：没有图时不会有它。
    QTimer *m_settleTimer = nullptr;
    QSize m_pendingSize;
    qreal m_pendingRatio = 0;
    bool m_pendingBlur = false;
    QList<GlassPanel> m_panels;
    bool m_tracking = false;
    int m_renderCount = 0;
    int m_blurCount = 0;
};

#endif // BACKDROP_H
