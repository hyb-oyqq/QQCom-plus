#include "backdrop.h"

#include "ui/appearance/backgroundimage.h"

#include <QEvent>
#include <QPaintDevice>
#include <QPainter>
#include <QWidget>

#include <utility>

Backdrop::Backdrop(QObject *parent) : QObject(parent) {}

void Backdrop::setSettings(const Appearance::Settings &settings)
{
    const Appearance::Settings previous = m_settings;
    m_settings = settings;
    if (settings.background != previous.background) {
        // 读不出来（文件被删、挪走或损坏）就当没有图：宿主照常按默认外观画。
        m_image = settings.background.isEmpty() ? QImage()
                                                : BackgroundImage::load(settings.background, nullptr);
        dropCaches();
    } else if (settings.fill != previous.fill) {
        dropCaches();
    } else if (settings.blur != previous.blur) {
        m_blurred = QImage();
    }
    setTracking(hasImage());
    if (settings != previous) emit changed();
}

void Backdrop::paint(QPainter &painter, const QRect &targetInHost, const QSize &hostSize, bool blurred)
{
    if (m_image.isNull() || hostSize.isEmpty()) return;
    const QRect target = targetInHost.intersected(QRect(QPoint(0, 0), hostSize));
    if (target.isEmpty()) return;
    const qreal ratio = painter.device() ? painter.device()->devicePixelRatio() : 1.0;
    const QSize pixelSize = (QSizeF(hostSize) * ratio).toSize();
    const QImage &image = blurred ? blurredImage(pixelSize, ratio) : rendered(pixelSize, ratio);
    if (image.isNull()) return;
    // 源矩形按图片像素取，目标按逻辑坐标给：像素比一致时是一比一的拷贝，不缩放。
    const QRectF source(target.x() * ratio, target.y() * ratio, target.width() * ratio,
        target.height() * ratio);
    painter.drawImage(QRectF(target), image, source);
}

void Backdrop::addGlassPanel(QWidget *panel, int radius)
{
    if (!panel) return;
    for (const GlassPanel &known : std::as_const(m_panels))
        if (known.widget == panel) return;
    m_panels.append({panel, radius});
    if (m_tracking) {
        panel->installEventFilter(this);
        emit panelsChanged();
    }
}

bool Backdrop::eventFilter(QObject *watched, QEvent *event)
{
    switch (event->type()) {
    case QEvent::Move:
    case QEvent::Resize:
    case QEvent::Show:
    case QEvent::Hide:
    case QEvent::ParentChange:
        emit panelsChanged();
        break;
    default:
        break;
    }
    return QObject::eventFilter(watched, event);
}

void Backdrop::setTracking(bool on)
{
    if (m_tracking == on) return;
    m_tracking = on;
    for (const GlassPanel &panel : std::as_const(m_panels)) {
        if (!panel.widget) continue;
        if (on)
            panel.widget->installEventFilter(this);
        else
            panel.widget->removeEventFilter(this);
    }
}

void Backdrop::dropCaches()
{
    m_render = QImage();
    m_renderSize = QSize();
    m_renderRatio = 0;
    m_blurred = QImage();
    m_blurredSize = QSize();
    m_blurredRatio = 0;
    m_blurredRadius = -1;
}

const QImage &Backdrop::rendered(const QSize &pixelSize, qreal ratio)
{
    if (m_render.isNull() || m_renderSize != pixelSize || m_renderRatio != ratio) {
        m_render = BackgroundImage::render(m_image, pixelSize, m_settings.fill);
        m_render.setDevicePixelRatio(ratio);
        m_renderSize = pixelSize;
        m_renderRatio = ratio;
        ++m_renderCount;
    }
    return m_render;
}

const QImage &Backdrop::blurredImage(const QSize &pixelSize, qreal ratio)
{
    // 滑块上的模糊强度按逻辑像素算，高 DPI 下按像素比放大，看上去一样糊。
    const int radius = qRound(m_settings.blur * ratio);
    if (m_blurred.isNull() || m_blurredSize != pixelSize || m_blurredRatio != ratio
        || m_blurredRadius != radius) {
        m_blurred = BackgroundImage::blur(rendered(pixelSize, ratio), radius);
        m_blurred.setDevicePixelRatio(ratio);
        m_blurredSize = pixelSize;
        m_blurredRatio = ratio;
        m_blurredRadius = radius;
    }
    return m_blurred;
}
