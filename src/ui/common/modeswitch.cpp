#include "modeswitch.h"

#include "ui/common/apptheme.h"

#include <QFontMetrics>
#include <QPainter>

namespace {

// 每一档文字左右各留的空白，和滑块四周露出的轨道。
constexpr int SegmentPadding = 9;
constexpr int ThumbInset = 2;

} // namespace

ModeSwitch::ModeSwitch(const QString &leftText, const QString &rightText, QWidget *parent)
    : QAbstractButton(parent), m_left(leftText), m_right(rightText)
{
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::NoFocus);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    // 悬停进出时重画（滑块换悬停色）。
    setAttribute(Qt::WA_Hover);
    // 颜色是画的时候现取的：样式表文本没变时 Qt 不会替我们重画，主色和明暗变了自己刷一次。
    connect(AppTheme::instance(), &AppTheme::schemeChanged, this, qOverload<>(&QWidget::update));
    connect(AppTheme::instance(), &AppTheme::accentChanged, this, qOverload<>(&QWidget::update));
}

QSize ModeSwitch::sizeHint() const
{
    ensurePolished();
    const QFontMetrics metrics(font());
    const int text = qMax(metrics.horizontalAdvance(m_left), metrics.horizontalAdvance(m_right));
    return QSize((text + 2 * SegmentPadding) * 2, metrics.height() + 2 * ThumbInset + 4);
}

QSize ModeSwitch::minimumSizeHint() const
{
    return sizeHint();
}

void ModeSwitch::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const bool dark = AppTheme::isDark();
    const Appearance::AccentPalette palette = AppTheme::accentPalette();

    // 轨道：比状态栏里别的浅底块深一档，始终不透明。边线退半个像素，1px 的线才落在像素正中。
    const QRectF outer(rect());
    const QRectF track = outer.adjusted(0.5, 0.5, -0.5, -0.5);
    painter.setPen(dark ? QColor(0x43, 0x4d, 0x64) : QColor(0xc3, 0xcc, 0xda));
    painter.setBrush(dark ? QColor(0x1e, 0x24, 0x33) : QColor(0xe4, 0xea, 0xf4));
    painter.drawRoundedRect(track, track.height() / 2, track.height() / 2);

    // 两档和滑块按控件自己的整像素矩形分：滑块没有边线，落在半像素上边缘会发虚。
    const qreal half = outer.width() / 2;
    const QRectF leftHalf(outer.left(), outer.top(), half, outer.height());
    const QRectF rightHalf(outer.left() + half, outer.top(), half, outer.height());
    const QRectF thumb = (isChecked() ? rightHalf : leftHalf)
        .adjusted(ThumbInset, ThumbInset, -ThumbInset, -ThumbInset);
    QColor fill = palette.accent;
    if (!isEnabled()) fill = palette.disabled;
    else if (isDown()) fill = palette.pressed;
    else if (underMouse()) fill = palette.hover;
    painter.setPen(Qt::NoPen);
    painter.setBrush(fill);
    painter.drawRoundedRect(thumb, thumb.height() / 2, thumb.height() / 2);

    // 当前档：滑块上的字色，保留样式表给的字重；另一档：常规字重的次要字色。
    const QColor current = isEnabled() ? palette.onAccent : palette.onAccentDisabled;
    const QColor other = dark ? QColor(0xc5, 0xd0, 0xe0) : QColor(0x3d, 0x4c, 0x66);
    QFont plain = font();
    plain.setWeight(QFont::Normal);
    const auto drawLabel = [&](const QRectF &area, const QString &text, bool active) {
        painter.setFont(active ? font() : plain);
        painter.setPen(active ? current : other);
        painter.drawText(area, Qt::AlignCenter, text);
    };
    drawLabel(leftHalf, m_left, !isChecked());
    drawLabel(rightHalf, m_right, isChecked());
}
