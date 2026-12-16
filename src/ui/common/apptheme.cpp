#include "apptheme.h"

#include <QApplication>
#include <QFile>
#include <QHash>
#include <QStyleHints>
#include <QtGlobal>

namespace {

// 两份模板里不随主色变的底色，与填模板前的字面值一致。
const QColor WindowLight(0xe9, 0xed, 0xf4);
const QColor WindowDark(0x1a, 0x1f, 0x2e);
const QColor PanelLight(0xff, 0xff, 0xff);
const QColor PanelDark(0x24, 0x29, 0x36);
const QColor DataLight(0xf4, 0xf6, 0xfa);
const QColor DataDark(0x1e, 0x24, 0x33);
// 指令行拖动手柄的底色。
const QColor HandleLight(0xf1, 0xf5, 0xf9);
const QColor HandleDark(0x2d, 0x35, 0x48);
// 暗色表里表头分区的悬停底色（浅色表没有这条）。
const QColor HeaderHoverDark(0x25, 0x2b, 0x3d);

QString readTemplate(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

// 模板在资源里不变，读一次留着：拖滑块时每一步都要重新填。
const QString &templateText(bool dark)
{
    static const QString light = readTemplate(QStringLiteral(":/styles/workbench.qss"));
    static const QString darkText = readTemplate(QStringLiteral(":/styles/workbench-dark.qss"));
    return dark ? darkText : light;
}

// 把 @name@ 换成表里的值，一遍扫完；换进去的文本不会再被当成 token。
QString fillTokens(const QString &text, const QHash<QString, QString> &values)
{
    QString out;
    out.reserve(text.size() + 1024);
    int pos = 0;
    while (pos < text.size()) {
        const int open = text.indexOf(QLatin1Char('@'), pos);
        const int close = open < 0 ? -1 : text.indexOf(QLatin1Char('@'), open + 1);
        if (close < 0) {
            out += QStringView(text).mid(pos);
            break;
        }
        out += QStringView(text).mid(pos, open - pos);
        const QString name = text.mid(open + 1, close - open - 1);
        const auto found = values.constFind(name);
        if (found != values.constEnd())
            out += found.value();
        else
            qWarning("样式表模板里有未知的 token：@%s@", qPrintable(name));
        pos = close + 1;
    }
    return out;
}

QString rgbaText(const QColor &color, int alpha)
{
    return QStringLiteral("rgba(%1, %2, %3, %4)")
        .arg(color.red()).arg(color.green()).arg(color.blue()).arg(alpha);
}

} // namespace

AppTheme::AppTheme(QObject *parent) : QObject(parent) {}

AppTheme *AppTheme::instance()
{
    static AppTheme *theme = new AppTheme(qApp);
    return theme;
}

bool AppTheme::isDark()
{
    return instance()->m_dark;
}

AppTheme::Mode AppTheme::mode()
{
    return instance()->m_mode;
}

AppTheme::Mode AppTheme::modeFromKey(const QString &key)
{
    if (key == QLatin1String("light")) return Mode::Light;
    if (key == QLatin1String("dark")) return Mode::Dark;
    return Mode::System;
}

QString AppTheme::modeKey(Mode mode)
{
    switch (mode) {
    case Mode::Light: return QStringLiteral("light");
    case Mode::Dark: return QStringLiteral("dark");
    case Mode::System: break;
    }
    return QStringLiteral("system");
}

void AppTheme::install(QApplication *app)
{
    auto *theme = instance();
    if (theme->m_installed || !app) return;
    theme->m_installed = true;
    theme->applyResolved();
    connect(app->styleHints(), &QStyleHints::colorSchemeChanged, theme, [theme](Qt::ColorScheme) {
        // 手动钉住亮色或暗色时，系统切换不能把样式表换回去。
        if (theme->m_applying || theme->m_mode != Mode::System) return;
        const bool wasDark = theme->m_dark;
        theme->applyResolved();
        if (theme->m_dark != wasDark) emit theme->schemeChanged();
    });
}

void AppTheme::setMode(Mode mode)
{
    auto *theme = instance();
    if (theme->m_hasApplied && theme->m_mode == mode) return;
    theme->m_mode = mode;
    const bool wasDark = theme->m_dark;
    theme->applyResolved();
    if (theme->m_dark != wasDark) emit theme->schemeChanged();
}

void AppTheme::setAppearance(const Appearance::Settings &settings, bool backgroundShown)
{
    auto *theme = instance();
    const bool accentDiffers = theme->m_appearance.accent.rgb() != settings.accent.rgb();
    theme->m_appearance = settings;
    theme->m_backgroundShown = backgroundShown;
    // 还没套用过样式表（入口没跑 install / setMode）就只记下，套用时一并生效。
    if (theme->m_hasApplied) theme->applyStyleSheet();
    if (accentDiffers) emit theme->accentChanged();
}

const Appearance::Settings &AppTheme::appearance()
{
    return instance()->m_appearance;
}

bool AppTheme::backgroundShown()
{
    return instance()->m_backgroundShown;
}

Appearance::AccentPalette AppTheme::accentPalette()
{
    const auto *theme = instance();
    return Appearance::accentPalette(theme->m_appearance.accent, theme->m_dark);
}

QColor AppTheme::accent()
{
    return accentPalette().accent;
}

QColor AppTheme::onAccent()
{
    return accentPalette().onAccent;
}

QColor AppTheme::accentInk()
{
    return accentPalette().ink;
}

QColor AppTheme::windowColor()
{
    return isDark() ? WindowDark : WindowLight;
}

QColor AppTheme::panelColor()
{
    return isDark() ? PanelDark : PanelLight;
}

QColor AppTheme::dataColor()
{
    return isDark() ? DataDark : DataLight;
}

QString AppTheme::defaultStyleSheet(bool dark)
{
    return styleSheet(dark, Appearance::Settings{}, false);
}

QString AppTheme::styleSheet(bool dark, const Appearance::Settings &settings, bool backgroundShown)
{
    const Appearance::AccentPalette p = Appearance::accentPalette(settings.accent, dark);
    QHash<QString, QString> values{
        {QStringLiteral("accent"), p.accent.name()},
        {QStringLiteral("border"), p.border.name()},
        {QStringLiteral("hover"), p.hover.name()},
        {QStringLiteral("pressed"), p.pressed.name()},
        {QStringLiteral("pressedBorder"), p.pressedBorder.name()},
        {QStringLiteral("checkedPressed"), p.checkedPressed.name()},
        {QStringLiteral("disabled"), p.disabled.name()},
        {QStringLiteral("disabledBorder"), p.disabledBorder.name()},
        {QStringLiteral("onAccent"), p.onAccent.name()},
        {QStringLiteral("onAccentDisabled"), p.onAccentDisabled.name()},
        {QStringLiteral("selection"), p.selection.name()},
        {QStringLiteral("selectionText"), p.selectionText.name()},
        {QStringLiteral("itemSelected"), p.itemSelected.name()},
        {QStringLiteral("itemSelectedText"), p.itemSelectedText.name()},
        {QStringLiteral("focusBorder"), p.focusBorder.name()},
        {QStringLiteral("tabText"), p.tabText.name()},
        {QStringLiteral("tabUnderline"), p.tabUnderline.name()},
        {QStringLiteral("checkDisabled"), p.checkDisabled.name()},
        {QStringLiteral("checkDisabledBorder"), p.checkDisabledBorder.name()},
        {QStringLiteral("checkIcon"), p.checkIcon}};

    // 背景相关：没有背景图时全部不透明（逐字等于原来的字面值）。有背景图时：
    //   整个窗口：窗口底透明，卡片、端口条、指令面板（连同里面的指令表）、状态栏换成「面板色 + alpha」；
    //   仅端口栏：窗口底透明，只有端口条带 alpha；
    //   仅数据区：面板与窗口底不变。
    // 监视区与空状态的底在「整个窗口」「仅数据区」时透明，由数据区自己铺图和遮罩。
    const QColor panel = dark ? PanelDark : PanelLight;
    const QColor window = dark ? WindowDark : WindowLight;
    const int opacity = qBound(Appearance::PanelOpacityMin, settings.panelOpacity,
        Appearance::PanelOpacityMax);
    const bool wholeWindow = backgroundShown && settings.placement == Appearance::Placement::Window;
    // 整个窗口 + 毛玻璃用自己的不透明度；其余（半透明、仅端口栏）仍用 panelOpacity。
    const int shownOpacity = wholeWindow && settings.effect == Appearance::Effect::Frosted
        ? qBound(Appearance::FrostedOpacityMin, settings.frostedOpacity, Appearance::FrostedOpacityMax)
        : opacity;
    const int alpha = qRound(255 * shownOpacity / 100.0);
    const bool portBarOnly = backgroundShown && settings.placement == Appearance::Placement::PortBar;
    const bool dataBackdrop = backgroundShown
        && (settings.placement == Appearance::Placement::Window
            || settings.placement == Appearance::Placement::DataArea);
    const QString panelSolid = panel.name();
    const QString panelGlass = rgbaText(panel, alpha);
    values.insert(QStringLiteral("windowBg"),
        wholeWindow || portBarOnly ? QStringLiteral("transparent") : window.name());
    values.insert(QStringLiteral("surfaceBg"), wholeWindow ? panelGlass : panelSolid);
    values.insert(QStringLiteral("endpointBarBg"), wholeWindow || portBarOnly ? panelGlass : panelSolid);
    values.insert(QStringLiteral("commandPanelBg"), wholeWindow ? panelGlass : panelSolid);
    // 指令表占了指令面板的绝大部分：表格底留着不透明的面板色，整块面板就看不出是玻璃。
    // 整窗铺图时表格底透明，透出面板那一层；表头和拖动手柄是盖在上面的色块，带同一 alpha。
    // 行里的勾选框、输入框和发送按钮保持不透明，和端口栏里的控件一样。
    const QColor data = dark ? DataDark : DataLight;
    const QColor handle = dark ? HandleDark : HandleLight;
    values.insert(QStringLiteral("commandTableBg"), wholeWindow ? QStringLiteral("transparent") : panelSolid);
    values.insert(QStringLiteral("commandHeaderBg"), wholeWindow ? rgbaText(data, alpha) : data.name());
    values.insert(QStringLiteral("commandHandleBg"), wholeWindow ? rgbaText(handle, alpha) : handle.name());
    values.insert(QStringLiteral("statusBarBg"), wholeWindow ? panelGlass : panelSolid);
    // 监视区（完整视图和大历史切换编码时的局部预览页）、空状态与发送框、字节预览在模板里共用一块规则
    // （底色不透明）。要透明的几个单独追加在样式表末尾：同特异性，后写的生效；发送框与字节预览不受影响。
    QString backdropRules;
    if (dataBackdrop)
        backdropRules += QStringLiteral("QPlainTextEdit#trafficText { background: transparent; }\n"
                                        "QPlainTextEdit#trafficPreview { background: transparent; }\n"
                                        "QLabel#EmptyState { background: transparent; }\n");
    // 发送卡片的页签条用不透明的卡片色补页签间的空隙。整窗铺图时卡片本身是半透明玻璃，
    // 页签条改透明，透出卡片自己的底，不再横着一条实心色带。
    if (wholeWindow)
        backdropRules += QStringLiteral("SendPanel QTabBar { background: transparent; }\n");
    // 指令表的表头控件自己会铺一层默认底，垫在各分区半透明的底色下面：整窗铺图时去掉，
    // 分区才是盖在面板玻璃上，而不是盖在一条灰底上。模板里没有这条规则，默认外观不变。
    if (wholeWindow)
        backdropRules += QStringLiteral("CommandPanel QHeaderView { background: transparent; }\n");
    // 暗色表另有一条通用的表头悬停底色，带伪状态，压得过指令表的分区规则：鼠标移上去那一格会变回实心。
    // 整窗铺图时给它同一 alpha。
    if (wholeWindow && dark)
        backdropRules += QStringLiteral("CommandPanel QHeaderView::section:hover { background: %1; }\n")
                             .arg(rgbaText(HeaderHoverDark, alpha));
    values.insert(QStringLiteral("backdropRules"), backdropRules);

    return fillTokens(templateText(dark), values);
}

void AppTheme::applyStyleSheet()
{
    // 文本没变就不重设：整份样式表重套会让每个控件重新求值。
    const QString sheet = styleSheet(m_dark, m_appearance, m_backgroundShown);
    if (qApp->styleSheet() != sheet) qApp->setStyleSheet(sheet);
}

void AppTheme::applyResolved()
{
    if (!qApp) return;
    m_applying = true;
    auto *hints = qApp->styleHints();
    if (m_mode == Mode::Light)
        hints->setColorScheme(Qt::ColorScheme::Light);
    else if (m_mode == Mode::Dark)
        hints->setColorScheme(Qt::ColorScheme::Dark);
    else
        hints->unsetColorScheme();

    const bool dark = hints->colorScheme() == Qt::ColorScheme::Dark;
    // 同一明暗再套一遍整份样式表会让每个控件重新求值，切换「跟随系统」但系统本来就是
    // 当前这档时跳过。明暗变了必须换表：表里的颜色盖住调色板。
    if (!m_hasApplied || dark != m_dark) {
        m_dark = dark;
        applyStyleSheet();
    }
    m_hasApplied = true;
    m_applying = false;
}
