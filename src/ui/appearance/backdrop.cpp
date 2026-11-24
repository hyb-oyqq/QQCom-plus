#include "backdrop.h"

#include "ui/appearance/backgroundimage.h"

#include <QEvent>
#include <QPaintDevice>
#include <QPainter>
#include <QTimer>
#include <QWidget>

#include <utility>

namespace {

// 缩放停住多久后按最终尺寸重铺。拖窗口边缘时每一帧都是新尺寸，这段时间里只拉伸旧图。
constexpr int SettleDelayMs = 120;

} // namespace

Backdrop::Backdrop(QObject *parent) : QObject(parent) {}

void Backdrop::setSettings(const Appearance::Settings &settings)
{
    const Appearance::Settings previous = m_settings;
    m_settings = settings;
    if (settings.background != previous.background) {
        // 读不出来（文件被删、挪走或损坏）就当没有图：宿主照常按默认外观画。
        m_image = settings.background.isEmpty() ? QImage()
                                                : BackgroundImage::load(settings.background, nullptr);
        // 读进来就转成预乘格式：铺图时不必每次再把整张原图（最长 3840 px）转一遍。
        if (!m_image.isNull() && m_image.format() != QImage::Format_ARGB32_Premultiplied)
            m_image = m_image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        dropCaches();
    } else if (settings.fill != previous.fill || settings.placement != previous.placement) {
        // 换了铺在哪里，宿主也换了（窗口、数据区、端口栏）：上一个宿主的缓存拉伸过来是错的图。
        dropCaches();
    } else if (settings.blur != previous.blur || settings.glassBrightness != previous.glassBrightness
               || settings.glassSaturation != previous.glassSaturation) {
        m_blurred = QImage();
        m_pendingBlur = false;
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
    const QImage &cache = blurred ? m_blurred : m_render;
    const bool hit = !cache.isNull()
        && (blurred ? m_blurredSize == pixelSize && m_blurredRatio == ratio
                          && m_blurredRadius == qRound(m_settings.blur * ratio)
                          && m_blurredBrightness == m_settings.glassBrightness
                          && m_blurredSaturation == m_settings.glassSaturation
                    : m_renderSize == pixelSize && m_renderRatio == ratio);
    if (!hit && !cache.isNull()) {
        // 尺寸在变：旧图按比例拉伸到新尺寸顶上（只是一次缩放拷贝），停住后再按最终尺寸重铺。
        const qreal sx = cache.width() / qreal(hostSize.width());
        const qreal sy = cache.height() / qreal(hostSize.height());
        painter.drawImage(QRectF(target), cache,
            QRectF(target.x() * sx, target.y() * sy, target.width() * sx, target.height() * sy));
        scheduleSettle(pixelSize, ratio, blurred);
        return;
    }
    // 回到了缓存的尺寸：等着的那个尺寸已经用不上了。
    if (hit && m_pendingSize.isValid() && m_pendingSize != pixelSize) cancelSettle();
    // 命中缓存，或还没有任何缓存（第一次画）：当场铺。
    const QImage &image = hit ? cache
                              : (blurred ? blurredImage(pixelSize, ratio) : rendered(pixelSize, ratio));
    if (image.isNull()) return;
    // 源矩形按图片像素取，目标按逻辑坐标给：像素比一致时是一比一的拷贝，不缩放。
    const QRectF source(target.x() * ratio, target.y() * ratio, target.width() * ratio,
        target.height() * ratio);
    painter.drawImage(QRectF(target), image, source);
}

void Backdrop::settleNow()
{
    if (m_settleTimer) m_settleTimer->stop();
    if (!m_pendingSize.isValid()) return;
    const QSize size = m_pendingSize;
    const qreal ratio = m_pendingRatio;
    const bool blur = m_pendingBlur;
    cancelSettle();
    if (m_image.isNull()) return;
    rendered(size, ratio);
    if (blur) blurredImage(size, ratio);
    emit changed();
}

void Backdrop::scheduleSettle(const QSize &pixelSize, qreal ratio, bool blurred)
{
    const bool sizeChanged = m_pendingSize != pixelSize || m_pendingRatio != ratio;
    if (sizeChanged) {
        m_pendingSize = pixelSize;
        m_pendingRatio = ratio;
        m_pendingBlur = false;
    }
    m_pendingBlur = m_pendingBlur || blurred;
    if (!m_settleTimer) {
        m_settleTimer = new QTimer(this);
        m_settleTimer->setSingleShot(true);
        m_settleTimer->setInterval(SettleDelayMs);
        connect(m_settleTimer, &QTimer::timeout, this, &Backdrop::settleNow);
    }
    // 只有等的尺寸变了才重新计时。同一尺寸的重画（数据区每批新数据都会重画）不能把计时往后推，
    // 否则数据一直在来就一直不重铺，画面停在拉伸的旧图上。
    if (sizeChanged || !m_settleTimer->isActive()) m_settleTimer->start();
}

void Backdrop::cancelSettle()
{
    if (m_settleTimer) m_settleTimer->stop();
    m_pendingSize = QSize();
    m_pendingRatio = 0;
    m_pendingBlur = false;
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
    cancelSettle();
    m_render = QImage();
    m_renderSize = QSize();
    m_renderRatio = 0;
    m_blurred = QImage();
    m_blurredSize = QSize();
    m_blurredRatio = 0;
    m_blurredRadius = -1;
    m_blurredBrightness = 0;
    m_blurredSaturation = 100;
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
        || m_blurredRadius != radius || m_blurredBrightness != m_settings.glassBrightness
        || m_blurredSaturation != m_settings.glassSaturation) {
        // 亮度与饱和度在这里一次做完，随模糊图一起缓存；默认值时 adjustGlass 原样返回，不多一遍处理。
        m_blurred = BackgroundImage::adjustGlass(
            BackgroundImage::blur(rendered(pixelSize, ratio), radius),
            m_settings.glassBrightness, m_settings.glassSaturation);
        m_blurred.setDevicePixelRatio(ratio);
        m_blurredSize = pixelSize;
        m_blurredRatio = ratio;
        m_blurredRadius = radius;
        m_blurredBrightness = m_settings.glassBrightness;
        m_blurredSaturation = m_settings.glassSaturation;
        ++m_blurCount;
    }
    return m_blurred;
}
