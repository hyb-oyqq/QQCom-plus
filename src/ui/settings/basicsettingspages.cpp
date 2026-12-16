#include "basicsettingspages.h"
#include "ui/appearance/backgroundimage.h"
#include "ui/common/apptheme.h"
#include "ui/common/styledialogs.h"
#include "ui/panels/traffic/trafficpanel.h"

#include <QAction>
#include <QCheckBox>
#include <QColorDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGridLayout>
#include <QGroupBox>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPushButton>
#include <QRadioButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>

// ---- 常规 ----

GeneralSettingsPage::GeneralSettingsPage(const SettingsContext &context, QWidget *parent)
    : SettingsPage(parent), m_context(context)
{
    setObjectName(QStringLiteral("settingsPageGeneral"));
    auto *layout = settingsPageLayout(this);
    auto *stayOnTop = new QCheckBox(tr("窗口置顶"), this);
    stayOnTop->setObjectName(QStringLiteral("settingsStayOnTop"));
    bindToggle(stayOnTop, context.stayOnTop);
    layout->addWidget(stayOnTop);
    m_expert = new QCheckBox(tr("专家模式"), this);
    m_expert->setObjectName(QStringLiteral("settingsExpertMode"));
    m_expert->setToolTip(tr("勾选：专家模式，全功能界面；不勾：普通模式，只留常用功能"));
    m_expert->setEnabled(bool(context.expertMode));
    showExpert(context.expertMode ? context.expertMode() : true);
    layout->addWidget(m_expert);
    layout->addStretch(1);
    m_snapshot.add(context.stayOnTop);
}

QString GeneralSettingsPage::title() const { return tr("常规"); }

void GeneralSettingsPage::showExpert(bool expert)
{
    const QSignalBlocker blocker(m_expert);
    m_expert->setChecked(expert);
}

void GeneralSettingsPage::capture()
{
    m_snapshot.capture();
    showExpert(m_context.expertMode ? m_context.expertMode() : true);
}

void GeneralSettingsPage::revert()
{
    m_snapshot.revert();
    // 勾选框只是暂存，取消只需放回当前的实际模式，对主窗口没有任何动作。
    showExpert(m_context.expertMode ? m_context.expertMode() : true);
}

bool GeneralSettingsPage::confirmCommit()
{
    // 只有「专家 → 精简」需要问：被拒绝就把勾选放回去，窗口留着让用户重新决定。
    const bool current = m_context.expertMode ? m_context.expertMode() : true;
    if (!current || m_expert->isChecked()) return true;
    if (!m_context.confirmLeaveExpert || m_context.confirmLeaveExpert()) return true;
    showExpert(true);
    return false;
}

void GeneralSettingsPage::commit()
{
    if (!m_context.expertMode || !m_context.setExpertMode) return;
    if (m_expert->isChecked() != m_context.expertMode()) m_context.setExpertMode(m_expert->isChecked());
}

void GeneralSettingsPage::restoreDefaults()
{
    if (m_context.stayOnTop) m_context.stayOnTop->setChecked(false);
}

// ---- 外观 ----

namespace {

constexpr int ThumbnailWidth = 78;
constexpr int ThumbnailHeight = 46;
constexpr int SliderPreviewDelayMs = 150;

// 圆形色块：常态一圈透明边，选中时描一圈跟文字同色的粗边。按钮自己的样式表压过应用级的悬停与
// 「勾选黄」，所以各状态都把底色写全。
QString swatchStyle(const QColor &color, bool dark)
{
    const QString ring = dark ? QStringLiteral("#e8ecf1") : QStringLiteral("#1f2a3d");
    return QStringLiteral(
               "QPushButton, QPushButton:hover, QPushButton:pressed, QPushButton:focus {"
               " background: %1; border: 2px solid transparent; border-radius: 12px;"
               " padding: 0; min-width: 0; min-height: 0; }"
               "QPushButton:checked, QPushButton:checked:hover, QPushButton:checked:pressed {"
               " background: %1; border: 3px solid %2; border-radius: 12px; }")
        .arg(color.name(), ring);
}

// 缩略图：图按「铺满裁切」缩到 78x46 后居中裁切，带圆角与一圈细边；没有图时只有一个空框。
QPixmap thumbnailPixmap(const QImage &image, qreal ratio)
{
    const QSize logical(ThumbnailWidth, ThumbnailHeight);
    QPixmap pixmap(logical * ratio);
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF frame = QRectF(QPointF(0, 0), QSizeF(logical)).adjusted(0.5, 0.5, -0.5, -0.5);
    QPainterPath shape;
    shape.addRoundedRect(frame, 4, 4);
    if (!image.isNull()) {
        const QSize pixels = logical * ratio;
        const QImage scaled = image.scaled(pixels, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
        const QPoint corner((scaled.width() - pixels.width()) / 2, (scaled.height() - pixels.height()) / 2);
        painter.setClipPath(shape);
        painter.drawImage(QRectF(QPointF(0, 0), QSizeF(logical)), scaled, QRectF(corner, QSizeF(pixels)));
        painter.setClipping(false);
    }
    painter.setPen(QColor(0x8b, 0x99, 0xb0));
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(shape);
    return pixmap;
}

} // namespace

AppearanceSettingsPage::AppearanceSettingsPage(const SettingsContext &context, QWidget *parent)
    : SettingsPage(parent), m_context(context)
{
    setObjectName(QStringLiteral("settingsPageAppearance"));
    auto *layout = settingsPageLayout(this);

    m_previewTimer = new QTimer(this);
    m_previewTimer->setSingleShot(true);
    m_previewTimer->setInterval(SliderPreviewDelayMs);
    connect(m_previewTimer, &QTimer::timeout, this, [this] { preview(); });

    // 一行一个「标签 + 控件」，三列：标签 / 控件 / 滑块读数。
    const auto makeGrid = [](QGroupBox *box) {
        auto *grid = new QGridLayout(box);
        grid->setContentsMargins(12, 10, 12, 10);
        grid->setHorizontalSpacing(10);
        grid->setVerticalSpacing(8);
        grid->setColumnMinimumWidth(0, 92);
        grid->setColumnStretch(1, 1);
        grid->setColumnMinimumWidth(2, 48);
        return grid;
    };
    const auto makeButton = [](const QString &text, const QString &name, QWidget *parent) {
        auto *button = new QPushButton(text, parent);
        button->setObjectName(name);
        button->setAutoDefault(false);
        return button;
    };

    // ---- 主题 ----
    auto *themeBox = new QGroupBox(tr("主题"), this);
    themeBox->setObjectName(QStringLiteral("appearanceThemeGroup"));
    auto *themeGrid = makeGrid(themeBox);
    themeGrid->addWidget(new QLabel(tr("明暗"), themeBox), 0, 0);
    auto *schemeRow = new QHBoxLayout;
    schemeRow->setSpacing(14);
    const auto radio = [this, themeBox, schemeRow](const QString &text, const QString &name, const QString &key) {
        auto *button = new QRadioButton(text, themeBox);
        button->setObjectName(name);
        connect(button, &QRadioButton::toggled, this, [this, key](bool on) {
            if (on) apply(key);
        });
        schemeRow->addWidget(button);
        return button;
    };
    m_light = radio(tr("亮色"), QStringLiteral("settingsSchemeLight"), QStringLiteral("light"));
    m_dark = radio(tr("暗色"), QStringLiteral("settingsSchemeDark"), QStringLiteral("dark"));
    m_system = radio(tr("跟随系统"), QStringLiteral("settingsSchemeSystem"), QStringLiteral("system"));
    schemeRow->addStretch(1);
    themeGrid->addLayout(schemeRow, 0, 1, 1, 2);

    themeGrid->addWidget(new QLabel(tr("主色"), themeBox), 1, 0);
    auto *accentRow = new QHBoxLayout;
    accentRow->setSpacing(8);
    const auto presets = Appearance::presets();
    for (int i = 0; i < presets.size(); ++i) {
        auto *swatch = new QPushButton(themeBox);
        swatch->setObjectName(QStringLiteral("appearancePreset%1").arg(i));
        swatch->setCheckable(true);
        swatch->setAutoDefault(false);
        swatch->setFixedSize(24, 24);
        swatch->setCursor(Qt::PointingHandCursor);
        swatch->setToolTip(presets.at(i).name);
        swatch->setAccessibleName(presets.at(i).name);
        const QColor color = presets.at(i).color;
        connect(swatch, &QPushButton::clicked, this, [this, color] { setAccent(color); });
        accentRow->addWidget(swatch);
        m_presets.append(swatch);
    }
    m_custom = makeButton(tr("自定义…"), QStringLiteral("appearanceCustomAccent"), themeBox);
    connect(m_custom, &QPushButton::clicked, this, [this] { chooseCustomAccent(); });
    accentRow->addSpacing(6);
    accentRow->addWidget(m_custom);
    accentRow->addStretch(1);
    themeGrid->addLayout(accentRow, 1, 1, 1, 2);
    layout->addWidget(themeBox);

    // ---- 背景图片 ----
    auto *imageBox = new QGroupBox(tr("背景图片"), this);
    imageBox->setObjectName(QStringLiteral("appearanceBackgroundGroup"));
    auto *grid = makeGrid(imageBox);
    int row = 0;
    grid->addWidget(new QLabel(tr("图片"), imageBox), row, 0, Qt::AlignTop);
    auto *imageRow = new QHBoxLayout;
    imageRow->setSpacing(10);
    m_thumbnail = new QLabel(imageBox);
    m_thumbnail->setObjectName(QStringLiteral("appearanceThumbnail"));
    m_thumbnail->setFixedSize(ThumbnailWidth, ThumbnailHeight);
    m_imageName = new QLabel(imageBox);
    m_imageName->setObjectName(QStringLiteral("appearanceImageName"));
    // 文件名可以很长：只让它占剩余宽度，不撑宽对话框。
    m_imageName->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_imageName->setMinimumWidth(40);
    auto *choose = makeButton(tr("选择…"), QStringLiteral("appearanceChooseImage"), imageBox);
    connect(choose, &QPushButton::clicked, this, [this] { chooseImage(); });
    m_clear = makeButton(tr("清  除"), QStringLiteral("appearanceClearImage"), imageBox);
    connect(m_clear, &QPushButton::clicked, this, [this] { clearImage(); });
    // 文件名在上、按钮在下：名字能用上整行剩余宽度。
    auto *imageActions = new QHBoxLayout;
    imageActions->setSpacing(10);
    imageActions->addWidget(choose);
    imageActions->addWidget(m_clear);
    imageActions->addStretch(1);
    auto *imageText = new QVBoxLayout;
    imageText->setSpacing(6);
    imageText->addStretch(1);
    imageText->addWidget(m_imageName);
    imageText->addLayout(imageActions);
    imageText->addStretch(1);
    imageRow->addWidget(m_thumbnail);
    imageRow->addLayout(imageText, 1);
    grid->addLayout(imageRow, row, 1, 1, 2);
    ++row;
    m_imageError = new QLabel(imageBox);
    m_imageError->setObjectName(QStringLiteral("appearanceImageError"));
    m_imageError->setWordWrap(true);
    m_imageError->setStyleSheet(QStringLiteral("color: #d64545;"));
    m_imageError->hide();
    grid->addWidget(m_imageError, row, 1, 1, 2);
    ++row;

    // 整行（标签 + 控件）一起登记，有图与否、铺在哪里决定它们能不能用。
    const auto addLabel = [&](const QString &text, QList<QWidget *> &rowWidgets) {
        auto *label = new QLabel(text, imageBox);
        grid->addWidget(label, row, 0);
        rowWidgets.append(label);
        return label;
    };
    const auto addCombo = [&](const QString &text, const QString &name, QList<QWidget *> &rowWidgets) {
        addLabel(text, rowWidgets);
        auto *combo = new QComboBox(imageBox);
        combo->setObjectName(name);
        grid->addWidget(combo, row, 1, 1, 2);
        rowWidgets.append(combo);
        ++row;
        return combo;
    };
    m_placement = addCombo(tr("铺在哪里"), QStringLiteral("appearancePlacement"), m_placementRow);
    m_placement->addItem(tr("整个窗口"), int(Appearance::Placement::Window));
    m_placement->addItem(tr("仅数据区"), int(Appearance::Placement::DataArea));
    m_placement->addItem(tr("仅端口栏"), int(Appearance::Placement::PortBar));
    m_fill = addCombo(tr("填充方式"), QStringLiteral("appearanceFill"), m_fillRow);
    m_fill->addItem(tr("铺满裁切"), int(Appearance::Fill::Cover));
    m_fill->addItem(tr("完整显示"), int(Appearance::Fill::Contain));
    m_fill->addItem(tr("拉伸"), int(Appearance::Fill::Stretch));
    m_fill->addItem(tr("平铺"), int(Appearance::Fill::Tile));
    m_fill->addItem(tr("居中"), int(Appearance::Fill::Center));

    addLabel(tr("面板效果"), m_effectRow);
    auto *effectRow = new QHBoxLayout;
    effectRow->setSpacing(14);
    m_translucent = new QRadioButton(tr("半透明"), imageBox);
    m_translucent->setObjectName(QStringLiteral("appearanceEffectTranslucent"));
    m_frosted = new QRadioButton(tr("毛玻璃"), imageBox);
    m_frosted->setObjectName(QStringLiteral("appearanceEffectFrosted"));
    effectRow->addWidget(m_translucent);
    effectRow->addWidget(m_frosted);
    effectRow->addStretch(1);
    grid->addLayout(effectRow, row, 1, 1, 2);
    m_effectRow << m_translucent << m_frosted;
    ++row;

    const auto addSlider = [&](const QString &text, const QString &name, int low, int high,
                               QList<QWidget *> &rowWidgets, QLabel *&value) {
        addLabel(text, rowWidgets);
        auto *slider = new QSlider(Qt::Horizontal, imageBox);
        slider->setObjectName(name);
        slider->setRange(low, high);
        grid->addWidget(slider, row, 1);
        value = new QLabel(imageBox);
        value->setObjectName(name + QStringLiteral("Value"));
        value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        grid->addWidget(value, row, 2);
        rowWidgets << slider << value;
        ++row;
        return slider;
    };
    m_opacity = addSlider(tr("面板不透明度"), QStringLiteral("appearancePanelOpacity"),
        Appearance::PanelOpacityMin, Appearance::PanelOpacityMax, m_opacityRow, m_opacityValue);
    m_blur = addSlider(tr("模糊强度"), QStringLiteral("appearanceBlur"), Appearance::BlurMin,
        Appearance::BlurMax, m_blurRow, m_blurValue);
    // 玻璃亮度、饱和度与模糊强度同进同退：只在「整个窗口 + 毛玻璃」时可用。
    m_brightness = addSlider(tr("玻璃亮度"), QStringLiteral("appearanceGlassBrightness"),
        Appearance::GlassBrightnessMin, Appearance::GlassBrightnessMax, m_blurRow, m_brightnessValue);
    m_saturation = addSlider(tr("玻璃饱和度"), QStringLiteral("appearanceGlassSaturation"),
        Appearance::GlassSaturationMin, Appearance::GlassSaturationMax, m_blurRow, m_saturationValue);
    m_mask = addSlider(tr("数据区遮罩"), QStringLiteral("appearanceDataMask"), Appearance::DataMaskMin,
        Appearance::DataMaskMax, m_maskRow, m_maskValue);

    auto *hint = new QLabel(tr("遮罩越浓，日志字越清楚、图越淡。"), imageBox);
    hint->setObjectName(QStringLiteral("Muted"));
    hint->setWordWrap(true);
    grid->addWidget(hint, row, 1, 1, 2);
    layout->addWidget(imageBox);
    layout->addStretch(1);

    // 改动即时预览。滑块拖动时的预览经定时器合并，松手时立刻套用。
    connect(m_placement, &QComboBox::currentIndexChanged, this, [this](int) {
        m_current.placement = Appearance::Placement(m_placement->currentData().toInt());
        showOpacity();
        showSliderValues();
        updateEnabled();
        preview();
    });
    connect(m_fill, &QComboBox::currentIndexChanged, this, [this](int) {
        m_current.fill = Appearance::Fill(m_fill->currentData().toInt());
        preview();
    });
    connect(m_frosted, &QRadioButton::toggled, this, [this](bool on) {
        m_current.effect = on ? Appearance::Effect::Frosted : Appearance::Effect::Translucent;
        showOpacity();
        showSliderValues();
        updateEnabled();
        preview();
    });
    const auto bindSlider = [this](QSlider *slider, std::function<int &()> field) {
        connect(slider, &QSlider::valueChanged, this, [this, field](int value) {
            field() = value;
            showSliderValues();
            m_previewTimer->start();
        });
        connect(slider, &QSlider::sliderReleased, this, [this] {
            m_previewTimer->stop();
            preview();
        });
    };
    const auto settingsField = [this](int Appearance::Settings::*member) {
        return std::function<int &()>([this, member]() -> int & { return m_current.*member; });
    };
    bindSlider(m_opacity, [this]() -> int & { return opacityField(); });
    bindSlider(m_blur, settingsField(&Appearance::Settings::blur));
    bindSlider(m_brightness, settingsField(&Appearance::Settings::glassBrightness));
    bindSlider(m_saturation, settingsField(&Appearance::Settings::glassSaturation));
    bindSlider(m_mask, settingsField(&Appearance::Settings::dataMask));
    // 色块的描边颜色跟着明暗换。
    connect(AppTheme::instance(), &AppTheme::schemeChanged, this, [this] { showAccent(); });

    // 原值由对话框加页时 capture() 记下；这里只让控件先指到当前外观。
    m_current = m_context.appearance ? m_context.appearance() : Appearance::Settings{};
    showSettings();
    showSelection(m_context.colorScheme ? m_context.colorScheme() : QStringLiteral("system"));
}

QString AppearanceSettingsPage::title() const { return tr("外观"); }

void AppearanceSettingsPage::setImagePicker(std::function<QString()> picker)
{
    m_imagePicker = std::move(picker);
}

void AppearanceSettingsPage::setColorPicker(std::function<QColor(const QColor &)> picker)
{
    m_colorPicker = std::move(picker);
}

void AppearanceSettingsPage::capture()
{
    m_original = m_context.colorScheme ? m_context.colorScheme() : QStringLiteral("system");
    m_originalAppearance = m_context.appearance ? m_context.appearance() : Appearance::Settings{};
    m_current = m_originalAppearance;
    showSettings();
}

void AppearanceSettingsPage::revert()
{
    // 取消之后不能再有排队中的预览落下来；确定时已复制好、没来得及提交的图也一并丢掉。
    m_previewTimer->stop();
    discardImport();
    apply(m_original);
    // 还原的是应用状态（主题与背景），没有任何文件和偏好被写过。
    m_current = m_originalAppearance;
    if (m_context.previewAppearance) m_context.previewAppearance(m_originalAppearance);
}

bool AppearanceSettingsPage::confirmCommit()
{
    // 没有改动、没有图、图没换（打开时就是这张），或图已经在配置目录里：不需要复制。
    if (m_current == m_originalAppearance || m_current.background.isEmpty()
        || m_current.background == m_originalAppearance.background
        || BackgroundImage::isStored(m_current.background))
        return true;
    if (!m_imported.isEmpty() && m_importedSource == m_current.background && QFileInfo::exists(m_imported))
        return true;
    discardImport();
    QString error;
    const QString imported = BackgroundImage::import(m_current.background, BackgroundImage::directory(), &error);
    if (imported.isEmpty()) {
        // 窗口留着，让用户看到原因，改选别的图或清除。
        showError(error.isEmpty() ? tr("无法保存这张图片。") : error);
        return false;
    }
    showError({});
    m_imported = imported;
    m_importedSource = m_current.background;
    return true;
}

void AppearanceSettingsPage::commit()
{
    // 排队中的滑块预览先落下：确定之后窗口不能停在一个没保存的预览上。拖回原值后立刻确定时，
    // 这一步就是把窗口放回与保存值一致的原样。
    const bool previewPending = m_previewTimer->isActive();
    m_previewTimer->stop();
    if (previewPending) preview();
    if (m_current == m_originalAppearance) return;
    Appearance::Settings result = m_current;
    // 只有图真的换了（或清了）才动 appearance/background 和配置目录里的图：另一个窗口可能已经换过图，
    // 这里还留着打开时的旧路径。
    const bool backgroundChanged = result.background != m_originalAppearance.background;
    if (!m_imported.isEmpty() && m_importedSource == result.background) result.background = m_imported;
    QString error;
    if (m_context.commitAppearance && !m_context.commitAppearance(result, backgroundChanged, &error)) {
        showError(error);
        return;
    }
    m_current = result;
    m_originalAppearance = result;
    m_imported.clear();
    m_importedSource.clear();
}

void AppearanceSettingsPage::restoreDefaults()
{
    m_previewTimer->stop();
    discardImport();
    apply(QStringLiteral("system"));
    m_current = Appearance::Settings{};
    showError({});
    showSettings();
    preview();
}

void AppearanceSettingsPage::apply(const QString &key)
{
    if (m_context.setColorScheme) m_context.setColorScheme(key);
    showSelection(key);
}

void AppearanceSettingsPage::showSelection(const QString &key)
{
    // 只更新勾选，不触发 toggled：应用已经由调用方做过。
    const QSignalBlocker a(m_light), b(m_dark), c(m_system);
    m_light->setChecked(key == QLatin1String("light"));
    m_dark->setChecked(key == QLatin1String("dark"));
    m_system->setChecked(key == QLatin1String("system"));
}

void AppearanceSettingsPage::showSettings()
{
    showAccent();
    showImage();
    {
        const QSignalBlocker a(m_placement), b(m_fill), c(m_translucent), d(m_frosted), e(m_opacity),
            f(m_blur), g(m_mask), h(m_brightness), i(m_saturation);
        m_placement->setCurrentIndex(m_placement->findData(int(m_current.placement)));
        m_fill->setCurrentIndex(m_fill->findData(int(m_current.fill)));
        m_translucent->setChecked(m_current.effect == Appearance::Effect::Translucent);
        m_frosted->setChecked(m_current.effect == Appearance::Effect::Frosted);
        m_opacity->setValue(opacityField());
        m_blur->setValue(m_current.blur);
        m_brightness->setValue(m_current.glassBrightness);
        m_saturation->setValue(m_current.glassSaturation);
        m_mask->setValue(m_current.dataMask);
    }
    showSliderValues();
    updateEnabled();
}

void AppearanceSettingsPage::showAccent()
{
    const auto presets = Appearance::presets();
    for (int i = 0; i < m_presets.size() && i < presets.size(); ++i) {
        QPushButton *swatch = m_presets.at(i);
        const QSignalBlocker blocker(swatch);
        swatch->setChecked(presets.at(i).color.rgb() == m_current.accent.rgb());
        swatch->setStyleSheet(swatchStyle(presets.at(i).color, AppTheme::isDark()));
    }
}

void AppearanceSettingsPage::showImage()
{
    const QString path = m_current.background;
    // 缩略图按路径缓存：路径没变就不再读图。读不出来（文件丢了、被占用、损坏）只按没有图显示，
    // 路径不从 m_current 里抹掉：否则没碰这一页点「确定」也会被当成清除，删掉保存的图和偏好。
    if (path.isEmpty()) {
        m_thumbnailPath.clear();
        m_imageUnreadable = false;
    } else if (path != m_thumbnailPath) {
        const QImage image = BackgroundImage::load(path, nullptr);
        m_thumbnailPath = path;
        m_imageUnreadable = image.isNull();
        if (!m_imageUnreadable) m_thumbnail->setPixmap(thumbnailPixmap(image, devicePixelRatioF()));
    }
    if (m_current.background.isEmpty() || m_imageUnreadable) {
        m_thumbnail->setPixmap(thumbnailPixmap(QImage(), devicePixelRatioF()));
        m_imageName->setText(tr("未选择图片"));
        m_imageName->setToolTip(QString());
    } else {
        m_imageName->setText(QFileInfo(m_current.background).fileName());
        m_imageName->setToolTip(QDir::toNativeSeparators(m_current.background));
    }
}

void AppearanceSettingsPage::showSliderValues()
{
    m_opacityValue->setText(tr("%1%").arg(opacityField()));
    m_blurValue->setText(tr("%1 px").arg(m_current.blur));
    // 亮度正数带 +，零与负数照常写（-20）。
    m_brightnessValue->setText(m_current.glassBrightness > 0 ? tr("+%1").arg(m_current.glassBrightness)
                                                             : tr("%1").arg(m_current.glassBrightness));
    m_saturationValue->setText(tr("%1%").arg(m_current.glassSaturation));
    m_maskValue->setText(tr("%1%").arg(m_current.dataMask));
}

int &AppearanceSettingsPage::opacityField()
{
    const bool frostedWindow = m_current.placement == Appearance::Placement::Window
        && m_current.effect == Appearance::Effect::Frosted;
    return frostedWindow ? m_current.frostedOpacity : m_current.panelOpacity;
}

void AppearanceSettingsPage::showOpacity()
{
    const QSignalBlocker blocker(m_opacity);
    m_opacity->setValue(opacityField());
}

void AppearanceSettingsPage::updateEnabled()
{
    // 没有图（含读不出来的图）：「图片」一行以外整组置灰。有图时还要看铺在哪里：面板效果、模糊
    // 只对整个窗口有意义，面板不透明度对整个窗口与端口栏，数据区遮罩对整个窗口与数据区。
    // 「清  除」只看有没有路径：读不出来的图也能明确清掉。
    const bool hasImage = !m_current.background.isEmpty() && !m_imageUnreadable;
    const bool window = m_current.placement == Appearance::Placement::Window;
    const bool ports = m_current.placement == Appearance::Placement::PortBar;
    const bool data = m_current.placement == Appearance::Placement::DataArea;
    const bool frosted = m_current.effect == Appearance::Effect::Frosted;
    const auto enable = [](const QList<QWidget *> &widgets, bool on) {
        for (auto *widget : widgets) widget->setEnabled(on);
    };
    enable(m_placementRow, hasImage);
    enable(m_fillRow, hasImage);
    enable(m_effectRow, hasImage && window);
    enable(m_opacityRow, hasImage && (window || ports));
    enable(m_blurRow, hasImage && window && frosted);
    enable(m_maskRow, hasImage && (window || data));
    m_clear->setEnabled(!m_current.background.isEmpty());
}

void AppearanceSettingsPage::showError(const QString &text)
{
    m_imageError->setText(text);
    m_imageError->setVisible(!text.isEmpty());
}

void AppearanceSettingsPage::preview()
{
    if (m_context.previewAppearance) m_context.previewAppearance(m_current);
}

void AppearanceSettingsPage::chooseImage()
{
    const QString path = m_imagePicker
        ? m_imagePicker()
        : StyleDialogs::getOpenFileName(window(), tr("选择背景图片"),
              QStandardPaths::writableLocation(QStandardPaths::PicturesLocation),
              tr("图片 (*.png *.jpg *.jpeg *.bmp *.gif *.webp)"));
    if (path.isEmpty()) return;
    // 先确认读得出来：读不出来就提示，外观保持不变。
    QString error;
    const QImage image = BackgroundImage::load(path, &error);
    if (image.isNull()) {
        showError(error.isEmpty() ? tr("无法读取这张图片。") : error);
        return;
    }
    showError({});
    discardImport();
    m_current.background = path;
    m_thumbnailPath = path;
    m_imageUnreadable = false;
    m_thumbnail->setPixmap(thumbnailPixmap(image, devicePixelRatioF()));
    m_imageName->setText(QFileInfo(path).fileName());
    m_imageName->setToolTip(QDir::toNativeSeparators(path));
    updateEnabled();
    // 预览直接读原图，不复制；复制留到「确定」。
    preview();
}

void AppearanceSettingsPage::clearImage()
{
    m_previewTimer->stop();
    discardImport();
    showError({});
    m_current.background.clear();
    showImage();
    updateEnabled();
    preview();
}

void AppearanceSettingsPage::chooseCustomAccent()
{
    const QColor chosen = m_colorPicker ? m_colorPicker(m_current.accent)
                                        : QColorDialog::getColor(m_current.accent, window(), tr("选择主色"));
    // 取消取色框得到无效颜色：什么都不改。
    if (!chosen.isValid()) return;
    setAccent(chosen);
}

void AppearanceSettingsPage::setAccent(const QColor &color)
{
    m_current.accent = QColor(color.rgb());
    showAccent();
    preview();
}

void AppearanceSettingsPage::discardImport()
{
    if (!m_imported.isEmpty()) QFile::remove(m_imported);
    m_imported.clear();
    m_importedSource.clear();
}

// ---- 数据显示 ----

DisplaySettingsPage::DisplaySettingsPage(const SettingsContext &context, QWidget *parent)
    : SettingsPage(parent), m_traffic(context.traffic)
{
    setObjectName(QStringLiteral("settingsPageDisplay"));
    auto *layout = settingsPageLayout(this);
    if (context.traffic) {
        const auto a = context.traffic->settingsActions();
        // 「显示前缀」必须第一个：快照还原时它先动，依赖它的开关才会恢复可用。
        m_actions = {a.prefix, a.showAnsi, a.prefixTimestamp, a.prefixLength, a.alwaysShowHex,
            a.autoWrap, a.showInfo, a.showWarning, a.showError, a.showState};
    }
    for (auto *action : std::as_const(m_actions)) {
        auto *box = new QCheckBox(this);
        box->setObjectName(QStringLiteral("settings_") + action->objectName());
        bindToggle(box, action);
        layout->addWidget(box);
        m_snapshot.add(action);
    }
    m_textFormat = addTextFormatRow(layout, this, QStringLiteral("settingsTrafficTextFormat"));
    if (m_traffic) {
        showTextFormat(m_textFormat, m_traffic->textFormat());
        // 改动即时预览：当前显示的是文本编码时画面跟着换，显示 HEX 等格式时只改记忆。
        connect(m_textFormat, &QComboBox::currentIndexChanged, this,
            [this](int) { m_traffic->setTextFormat(textFormatOf(m_textFormat)); });
    } else {
        m_textFormat->setEnabled(false);
    }
    layout->addStretch(1);
}

QString DisplaySettingsPage::title() const { return tr("数据显示"); }

void DisplaySettingsPage::capture()
{
    m_snapshot.capture();
    if (!m_traffic) return;
    m_events = m_traffic->rememberedEventChoices();
    m_originalText = m_traffic->textFormat();
    m_originalDisplay = m_traffic->displayFormat();
}

void DisplaySettingsPage::revert()
{
    m_snapshot.revert();
    if (!m_traffic) return;
    // 十个开关还原后，关前缀期间被预览改动的事件记忆还要放回，
    // 否则下次打开前缀、重启后读到的都是取消掉的那次选择。
    m_traffic->setRememberedEventChoices(m_events);
    // 先还原当前显示格式，再还原文本编码：显示 HEX 时预览只动了文本编码。
    m_traffic->setDisplayFormat(m_originalDisplay);
    m_traffic->setTextFormat(m_originalText);
    showTextFormat(m_textFormat, m_originalText);
}

void DisplaySettingsPage::restoreDefaults()
{
    if (m_traffic) m_textFormat->setCurrentIndex(m_textFormat->findData(
        static_cast<int>(PayloadCodec::Format::Utf8)));
    // 默认：始终显示 HEX 不勾，其余全勾。按列表顺序设，前缀先开，后面的开关才可用。
    for (auto *action : std::as_const(m_actions))
        action->setChecked(action->objectName() != QLatin1String("alwaysShowHex"));
}
