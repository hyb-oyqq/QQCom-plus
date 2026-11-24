#include "ui/appearance/appearancesettings.h"

#include "persistence/preferencesstore.h"

#include <QRegularExpression>

#include <algorithm>

namespace Appearance {

namespace {

// 偏好里的主色只认 #rrggbb；别的写法（颜色名、#rgb、乱码）都按非法值处理。
QColor accentFromText(const QString &text)
{
    static const QRegularExpression pattern(QStringLiteral("^#[0-9a-fA-F]{6}$"));
    if (!pattern.match(text).hasMatch())
        return defaultAccent();
    return QColor(text);
}

int boundedInt(const QVariant &value, int minimum, int maximum, int fallback)
{
    bool ok = false;
    const int number = value.toString().toInt(&ok);
    return ok ? std::clamp(number, minimum, maximum) : fallback;
}

} // namespace

QList<Preset> presets()
{
    return {
        {QStringLiteral("默认蓝"), QColor(QStringLiteral("#1d4ed8"))},
        {QStringLiteral("樱花粉"), QColor(QStringLiteral("#db2777"))},
        {QStringLiteral("薄荷绿"), QColor(QStringLiteral("#059669"))},
        {QStringLiteral("薰衣草紫"), QColor(QStringLiteral("#7c3aed"))},
        {QStringLiteral("活力橙"), QColor(QStringLiteral("#ea580c"))},
    };
}

QColor defaultAccent()
{
    return QColor(QStringLiteral("#1d4ed8"));
}

bool Settings::operator==(const Settings &other) const
{
    return accent.rgb() == other.accent.rgb() && background == other.background
        && placement == other.placement && fill == other.fill && effect == other.effect
        && panelOpacity == other.panelOpacity && blur == other.blur && dataMask == other.dataMask
        && frostedOpacity == other.frostedOpacity && glassBrightness == other.glassBrightness
        && glassSaturation == other.glassSaturation;
}

QString placementKey(Placement placement)
{
    switch (placement) {
    case Placement::DataArea:
        return QStringLiteral("data");
    case Placement::PortBar:
        return QStringLiteral("ports");
    case Placement::Window:
        break;
    }
    return QStringLiteral("window");
}

Placement placementFromKey(const QString &key)
{
    if (key == QLatin1String("data"))
        return Placement::DataArea;
    if (key == QLatin1String("ports"))
        return Placement::PortBar;
    return Placement::Window;
}

QString fillKey(Fill fill)
{
    switch (fill) {
    case Fill::Contain:
        return QStringLiteral("contain");
    case Fill::Stretch:
        return QStringLiteral("stretch");
    case Fill::Tile:
        return QStringLiteral("tile");
    case Fill::Center:
        return QStringLiteral("center");
    case Fill::Cover:
        break;
    }
    return QStringLiteral("cover");
}

Fill fillFromKey(const QString &key)
{
    if (key == QLatin1String("contain"))
        return Fill::Contain;
    if (key == QLatin1String("stretch"))
        return Fill::Stretch;
    if (key == QLatin1String("tile"))
        return Fill::Tile;
    if (key == QLatin1String("center"))
        return Fill::Center;
    return Fill::Cover;
}

QString effectKey(Effect effect)
{
    return effect == Effect::Frosted ? QStringLiteral("frosted") : QStringLiteral("translucent");
}

Effect effectFromKey(const QString &key)
{
    return key == QLatin1String("frosted") ? Effect::Frosted : Effect::Translucent;
}

Settings load(PreferencesStore *prefs)
{
    Settings settings;
    if (!prefs)
        return settings;
    settings.accent = accentFromText(prefs->value(QString::fromLatin1(AccentKey)).toString());
    settings.background = prefs->value(QString::fromLatin1(BackgroundKey)).toString();
    settings.placement = placementFromKey(prefs->value(QString::fromLatin1(PlacementKey)).toString());
    settings.fill = fillFromKey(prefs->value(QString::fromLatin1(FillKey)).toString());
    settings.effect = effectFromKey(prefs->value(QString::fromLatin1(EffectKey)).toString());
    settings.panelOpacity = boundedInt(prefs->value(QString::fromLatin1(PanelOpacityKey)),
        PanelOpacityMin, PanelOpacityMax, PanelOpacityDefault);
    settings.blur = boundedInt(prefs->value(QString::fromLatin1(BlurKey)), BlurMin, BlurMax, BlurDefault);
    settings.dataMask = boundedInt(prefs->value(QString::fromLatin1(DataMaskKey)),
        DataMaskMin, DataMaskMax, DataMaskDefault);
    settings.frostedOpacity = boundedInt(prefs->value(QString::fromLatin1(FrostedOpacityKey)),
        FrostedOpacityMin, FrostedOpacityMax, FrostedOpacityDefault);
    settings.glassBrightness = boundedInt(prefs->value(QString::fromLatin1(GlassBrightnessKey)),
        GlassBrightnessMin, GlassBrightnessMax, GlassBrightnessDefault);
    settings.glassSaturation = boundedInt(prefs->value(QString::fromLatin1(GlassSaturationKey)),
        GlassSaturationMin, GlassSaturationMax, GlassSaturationDefault);
    return settings;
}

void save(PreferencesStore *prefs, const Settings &settings, bool includeBackground)
{
    if (!prefs)
        return;
    const QColor accent = settings.accent.isValid() ? settings.accent : defaultAccent();
    prefs->setValue(QString::fromLatin1(AccentKey), accent.name(QColor::HexRgb));
    if (includeBackground) {
        if (settings.background.isEmpty())
            prefs->remove(QString::fromLatin1(BackgroundKey));
        else
            prefs->setValue(QString::fromLatin1(BackgroundKey), settings.background);
    }
    prefs->setValue(QString::fromLatin1(PlacementKey), placementKey(settings.placement));
    prefs->setValue(QString::fromLatin1(FillKey), fillKey(settings.fill));
    prefs->setValue(QString::fromLatin1(EffectKey), effectKey(settings.effect));
    prefs->setValue(QString::fromLatin1(PanelOpacityKey), settings.panelOpacity);
    prefs->setValue(QString::fromLatin1(BlurKey), settings.blur);
    prefs->setValue(QString::fromLatin1(DataMaskKey), settings.dataMask);
    prefs->setValue(QString::fromLatin1(FrostedOpacityKey), settings.frostedOpacity);
    prefs->setValue(QString::fromLatin1(GlassBrightnessKey), settings.glassBrightness);
    prefs->setValue(QString::fromLatin1(GlassSaturationKey), settings.glassSaturation);
}

} // namespace Appearance
