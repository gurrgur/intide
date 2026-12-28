// SPDX-License-Identifier: MIT
//
// Intide's Qt 6 platform theme (QT_QPA_PLATFORMTHEME=intide).
//
// The palette, fonts and icon theme come from ~/.config/kdeglobals, the file
// intide/common/qt_theme.py writes and KDE apps read themselves through
// KColorScheme. Sharing that one file is what keeps Qt apps, Qt Quick apps and
// KDE apps on the same colors, so no Plasma desktop (plasma-integration,
// xdg-desktop-portal-kde, plasma-workspace, kwin) has to be installed: this
// plugin only uses QtGui, the file, QtDBus-free file watching and, when built
// with it, KConfigCore to make KDE code in the app re-read the file.
//
// Qt apps in a KDE session get the same values from plasma-integration; the
// two plugins are interchangeable for intide's purposes.
//
// The theme derives from Qt's generic Unix theme rather than from
// QPlatformTheme directly: Qt implements the StatusNotifierItem tray there
// (createPlatformSystemTrayIcon), and without it QSystemTrayIcon reports "no
// system tray" and applications such as CoreCtrl never minimize to the tray.

#include <QApplication>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <memory>
#include <QFont>
#include <QGuiApplication>
#include <QHash>
#include <QPalette>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <QStyleHints>
#include <qpa/qwindowsysteminterface.h>
#include <QTimer>
#include <QtGlobal>
#include <private/qgenericunixtheme_p.h> // QGenericUnixTheme: Qt's tray/DBusMenu and icon paths
#include <qpa/qplatformtheme.h>
#include <qpa/qplatformthemeplugin.h>
#ifdef INTIDE_HAVE_KCONFIG
#include <KSharedConfig>
#endif

namespace {

// ---- kdeglobals ---------------------------------------------------------------------
// KConfig's format: [Group], [Group][Subgroup], key=value, '#' comments. Values
// are kept as written; colors are "R,G,B" (or "#RRGGBB" in hand-edited files).

using Group = QHash<QString, QString>;
using Entries = QHash<QString, Group>;

Entries readKdeglobals(const QString &path)
{
    Entries entries;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return entries;
    QString group;
    bool inGroup = false;
    while (!file.atEnd()) {
        const QString line = QString::fromUtf8(file.readLine()).trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        if (line.startsWith(QLatin1Char('[')) && line.endsWith(QLatin1Char(']'))) {
            group = line.mid(1, line.size() - 2);
            inGroup = true;
            continue;
        }
        const auto eq = line.indexOf(QLatin1Char('='));
        if (inGroup && eq > 0)
            entries[group].insert(line.left(eq).trimmed(), line.mid(eq + 1).trimmed());
    }
    return entries;
}

QString kdeglobalsPath()
{
    const QString config = QString::fromLocal8Bit(qgetenv("XDG_CONFIG_HOME"));
    if (config.startsWith(QLatin1Char('/')))
        return config + QStringLiteral("/kdeglobals");
    return QDir::homePath() + QStringLiteral("/.config/kdeglobals");
}

QColor parseColor(const QString &value, const QColor &fallback)
{
    if (value.isEmpty())
        return fallback;
    if (value.startsWith(QLatin1Char('#'))) {
        const QColor hex(value);
        return hex.isValid() ? hex : fallback;
    }
    const auto parts = value.split(QLatin1Char(','));
    if (parts.size() < 3)
        return fallback;
    bool ok = true;
    const int r = parts[0].trimmed().toInt(&ok);
    if (!ok)
        return fallback;
    const int g = parts[1].trimmed().toInt(&ok);
    if (!ok)
        return fallback;
    const int b = parts[2].trimmed().toInt(&ok);
    if (!ok)
        return fallback;
    return QColor(r, g, b);
}

// windeco's caption_foreground_for(): Windows' black/white caption text rule.
bool isDark(const QColor &color)
{
    return 0.25 * color.red() + 0.625 * color.green() + 0.125 * color.blue() <= 128.0;
}

// Colors for the 3D shading roles, as KColorScheme derives them from the
// window background. Without this a hand-built QPalette leaves Light/Midlight/
// Dark/Mid/Shadow black, which breaks frames and bevels in Breeze, Union and
// Fusion. Ported from KColorUtils/KColorScheme (LGPL), same input => same color.
qreal clamp01(qreal v)
{
    return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

qreal wrapHue(qreal v)
{
    const qreal r = std::fmod(v, 1.0);
    return r < 0.0 ? 1.0 + r : r;
}

qreal gamma(qreal v) { return std::pow(clamp01(v), 2.2); }
qreal igamma(qreal v) { return std::pow(clamp01(v), 1.0 / 2.2); }

const qreal lumaWeights[3] = {0.2126, 0.7152, 0.0722};

qreal luma(const QColor &c)
{
    return gamma(c.redF()) * lumaWeights[0] + gamma(c.greenF()) * lumaWeights[1] +
        gamma(c.blueF()) * lumaWeights[2];
}

struct Hcy
{
    qreal h = 0, c = 0, y = 0, a = 1;

    Hcy() = default;
    Hcy(qreal h, qreal c, qreal y, qreal a) : h(h), c(c), y(y), a(a) {}

    explicit Hcy(const QColor &color)
    {
        const qreal r = gamma(color.redF());
        const qreal g = gamma(color.greenF());
        const qreal b = gamma(color.blueF());
        a = color.alphaF();
        y = r * lumaWeights[0] + g * lumaWeights[1] + b * lumaWeights[2];
        const qreal p = std::max({r, g, b});
        const qreal n = std::min({r, g, b});
        const qreal d = 6.0 * (p - n);
        if (p == n)
            h = 0.0;
        else if (r == p)
            h = (g - b) / d;
        else if (g == p)
            h = (b - r) / d + 1.0 / 3.0;
        else
            h = (r - g) / d + 2.0 / 3.0;
        c = (r == g && g == b) ? 0.0 : std::max((y - n) / y, (p - y) / (1.0 - y));
    }

    QColor qColor() const
    {
        const qreal hh = wrapHue(h);
        const qreal cc = clamp01(c);
        const qreal yy = clamp01(y);
        const qreal hs = hh * 6.0;
        qreal th, tm;
        if (hs < 1.0) { th = hs; tm = lumaWeights[0] + lumaWeights[1] * th; }
        else if (hs < 2.0) { th = 2.0 - hs; tm = lumaWeights[1] + lumaWeights[0] * th; }
        else if (hs < 3.0) { th = hs - 2.0; tm = lumaWeights[1] + lumaWeights[2] * th; }
        else if (hs < 4.0) { th = 4.0 - hs; tm = lumaWeights[2] + lumaWeights[1] * th; }
        else if (hs < 5.0) { th = hs - 4.0; tm = lumaWeights[2] + lumaWeights[0] * th; }
        else { th = 6.0 - hs; tm = lumaWeights[0] + lumaWeights[2] * th; }

        qreal tn, to, tp;
        if (tm >= yy) {
            tp = yy + yy * cc * (1.0 - tm) / tm;
            to = yy + yy * cc * (th - tm) / tm;
            tn = yy - yy * cc;
        } else {
            tp = yy + (1.0 - yy) * cc;
            to = yy + (1.0 - yy) * cc * (th - tm) / (1.0 - tm);
            tn = yy - (1.0 - yy) * cc * tm / (1.0 - tm);
        }

        if (hs < 1.0) return QColor::fromRgbF(igamma(tp), igamma(to), igamma(tn), a);
        if (hs < 2.0) return QColor::fromRgbF(igamma(to), igamma(tp), igamma(tn), a);
        if (hs < 3.0) return QColor::fromRgbF(igamma(tn), igamma(tp), igamma(to), a);
        if (hs < 4.0) return QColor::fromRgbF(igamma(tn), igamma(to), igamma(tp), a);
        if (hs < 5.0) return QColor::fromRgbF(igamma(to), igamma(tn), igamma(tp), a);
        return QColor::fromRgbF(igamma(tp), igamma(tn), igamma(to), a);
    }
};

QColor shade(const QColor &color, qreal ky, qreal kc = 0.0)
{
    Hcy c(color);
    c.y = clamp01(c.y + ky);
    c.c = clamp01(c.c + kc);
    return c.qColor();
}

QColor darken(const QColor &color, qreal amount)
{
    Hcy c(color);
    c.y = clamp01(c.y * (1.0 - amount));
    return c.qColor();
}

enum ShadeRole { LightShade, MidlightShade, MidShade, DarkShade, ShadowShade };

QColor shadeRole(const QColor &color, ShadeRole role, qreal contrast)
{
    contrast = std::clamp(contrast, -1.0, 1.0);
    const qreal y = luma(color);
    const qreal yi = 1.0 - y;
    if (y < 0.006) {
        switch (role) {
        case LightShade: return shade(color, 0.05 + 0.95 * contrast);
        case MidShade: return shade(color, 0.01 + 0.20 * contrast);
        case DarkShade: return shade(color, 0.02 + 0.40 * contrast);
        default: return shade(color, 0.03 + 0.60 * contrast);
        }
    }
    if (y > 0.93) {
        switch (role) {
        case MidlightShade: return shade(color, -0.02 - 0.20 * contrast);
        case DarkShade: return shade(color, -0.06 - 0.60 * contrast);
        case ShadowShade: return shade(color, -0.10 - 0.90 * contrast);
        default: return shade(color, -0.04 - 0.40 * contrast);
        }
    }
    const qreal lightAmount = (0.05 + y * 0.55) * (0.25 + contrast * 0.75);
    const qreal darkAmount = (-y) * (0.55 + contrast * 0.35);
    switch (role) {
    case LightShade: return shade(color, lightAmount);
    case MidlightShade: return shade(color, (0.15 + 0.35 * yi) * lightAmount);
    case MidShade: return shade(color, (0.35 + 0.15 * y) * darkAmount);
    case DarkShade: return shade(color, darkAmount);
    default: return darken(shade(color, darkAmount), 0.5 + 0.3 * y);
    }
}

class IntideTheme final : public QGenericUnixTheme
{
public:
    IntideTheme();

    const QPalette *palette(Palette type = SystemPalette) const override;
    const QFont *font(Font type = SystemFont) const override;
    QVariant themeHint(ThemeHint hint) const override;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    Qt::ColorScheme colorScheme() const override;
#endif

private:
    void reload(bool initial);
    bool claimColorScheme();
    void setFonts(const Entries &entries);
    void watch();

    QString m_path;
    QPalette m_palette;
    QHash<int, QFont> m_fonts;
    QString m_iconTheme;
    bool m_dark = false;
    // Created lazily: QFileSystemWatcher builds its engine when constructed,
    // and there is no event dispatcher yet during QApplication construction.
    std::unique_ptr<QFileSystemWatcher> m_watcher;
    QTimer m_settle;
};

IntideTheme::IntideTheme()
    : m_path(kdeglobalsPath())
{
    m_settle.setSingleShot(true);
    m_settle.setInterval(100);
    QObject::connect(&m_settle, &QTimer::timeout, &m_settle, [this] {
        reload(false);
        watch();
    });
    reload(true);
    // QFileSystemWatcher creates its inotify engine in the thread's event
    // dispatcher, which does not exist yet while QApplication constructs the
    // platform theme. Watching here would silently never report changes.
    QTimer::singleShot(0, [this] { watch(); });
}

// The shell replaces kdeglobals with rename(), so the file itself disappears
// and has to be watched again; the directory watch covers that gap.
void IntideTheme::watch()
{
    if (!m_watcher) {
        m_watcher = std::make_unique<QFileSystemWatcher>();
        QObject::connect(m_watcher.get(), &QFileSystemWatcher::fileChanged, &m_settle,
                         [this] { m_settle.start(); });
        QObject::connect(m_watcher.get(), &QFileSystemWatcher::directoryChanged, &m_settle,
                         [this] { m_settle.start(); });
    }
    const QStringList dirs{QFileInfo(m_path).absolutePath()};
    if (m_watcher->directories() != dirs)
        m_watcher->addPaths(dirs);
    if (QFile::exists(m_path) && !m_watcher->files().contains(m_path))
        m_watcher->addPath(m_path);
}

void IntideTheme::reload(bool initial)
{
    const Entries entries = readKdeglobals(m_path);
    const auto value = [&entries](const char *group, const char *key) {
        return entries.value(QString::fromLatin1(group)).value(QString::fromLatin1(key));
    };
    // Fallbacks are Intide Light, for a session that has no kdeglobals yet.
    const auto groupColor = [&](const char *group, const char *key, const QColor &fallback) {
        return parseColor(value(group, key), fallback);
    };
    const QColor windowBg = groupColor("Colors:Window", "BackgroundNormal",
                                       groupColor("Colors:View", "BackgroundNormal",
                                                  QColor(0xf9, 0xf9, 0xf9)));
    const QColor windowFg = groupColor("Colors:Window", "ForegroundNormal", QColor(0x32, 0x32, 0x37));
    const QColor windowFgInactive = groupColor("Colors:Window", "ForegroundInactive", windowFg);
    const QColor viewBg = groupColor("Colors:View", "BackgroundNormal", QColor(0xff, 0xff, 0xff));
    const QColor viewFg = groupColor("Colors:View", "ForegroundNormal", windowFg);
    const QColor viewFgInactive = groupColor("Colors:View", "ForegroundInactive", windowFgInactive);
    const QColor buttonBg = groupColor("Colors:Button", "BackgroundNormal", QColor(0xfd, 0xfd, 0xfd));
    const QColor buttonFg = groupColor("Colors:Button", "ForegroundNormal", windowFg);
    const QColor buttonFgInactive = groupColor("Colors:Button", "ForegroundInactive", windowFgInactive);
    const QColor selectionBg = groupColor("Colors:Selection", "BackgroundNormal", QColor(0x35, 0x84, 0xe4));
    // Dark text, as in intide's light scheme, suits list items, which intide's
    // widget style fills in a pale color. Text fields fill selected text in
    // the accent color itself and take both colors from the palette.
    QColor selectionFg = groupColor("Colors:Selection", "ForegroundNormal", QColor(0xff, 0xff, 0xff));
    if (isDark(selectionBg) && isDark(selectionFg))
        selectionFg = Qt::white;
    const QColor selectionFgInactive =
        groupColor("Colors:Selection", "ForegroundInactive", selectionFg);
    const QColor tooltipBg = groupColor("Colors:Tooltip", "BackgroundNormal", viewBg);
    const QColor tooltipFg = groupColor("Colors:Tooltip", "ForegroundNormal", viewFg);

    QPalette palette;
    palette.setColor(QPalette::Window, windowBg);
    palette.setColor(QPalette::WindowText, windowFg);
    palette.setColor(QPalette::Base, viewBg);
    palette.setColor(QPalette::AlternateBase, groupColor("Colors:View", "BackgroundAlternate", viewBg));
    palette.setColor(QPalette::Text, viewFg);
    palette.setColor(QPalette::Button, buttonBg);
    palette.setColor(QPalette::ButtonText, buttonFg);
    palette.setColor(QPalette::Highlight, selectionBg);
    palette.setColor(QPalette::HighlightedText, selectionFg);
    palette.setColor(QPalette::ToolTipBase, tooltipBg);
    palette.setColor(QPalette::ToolTipText, tooltipFg);
    palette.setColor(QPalette::Link, groupColor("Colors:View", "ForegroundLink", windowFg));
    palette.setColor(QPalette::LinkVisited, groupColor("Colors:View", "ForegroundVisited", viewFg));
    palette.setColor(QPalette::PlaceholderText, viewFgInactive);
    bool contrastOk = false;
    const int contrastValue = value("KDE", "contrast").toInt(&contrastOk);
    const qreal contrast = 0.1 * (contrastOk ? contrastValue : 7);
    palette.setColor(QPalette::Light, shadeRole(windowBg, LightShade, contrast));
    palette.setColor(QPalette::Midlight, shadeRole(windowBg, MidlightShade, contrast));
    palette.setColor(QPalette::Mid, shadeRole(windowBg, MidShade, contrast));
    palette.setColor(QPalette::Dark, shadeRole(windowBg, DarkShade, contrast));
    palette.setColor(QPalette::Shadow, shadeRole(windowBg, ShadowShade, contrast));
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    palette.setColor(QPalette::Accent, selectionBg);
#endif
    // Disabled text takes the scheme's inactive foreground, as KDE paints it.
    palette.setColor(QPalette::Disabled, QPalette::WindowText, windowFgInactive);
    palette.setColor(QPalette::Disabled, QPalette::Text, viewFgInactive);
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, buttonFgInactive);
    palette.setColor(QPalette::Disabled, QPalette::HighlightedText, selectionFgInactive);

    const bool paletteChanged = palette != m_palette;
    m_palette = palette;
    m_iconTheme = value("Icons", "Theme");
    m_dark = isDark(windowBg);
    setFonts(entries);
    const QFont *systemFont = font(SystemFont);
    auto *widgetApp = qobject_cast<QApplication *>(QCoreApplication::instance());

    const bool follows = claimColorScheme();

    if (initial) {
        // Qt caches its default font before the platform theme's virtual
        // font() is consulted, so the selected font has to be pushed
        // explicitly. Qt applies the platform theme palette itself.
        if (systemFont)
            QGuiApplication::setFont(*systemFont);
        return;
    }

#ifdef INTIDE_HAVE_KCONFIG
    // KColorScheme, Breeze, Union and KIconLoader read kdeglobals through
    // KSharedConfig, which caches the file. Re-read it before Qt announces the
    // change: Dolphin asks KColorScheme for its view background on
    // PaletteChange and would get the old scheme. plasma-integration does the
    // same. The second object is the one KColorScheme opens by path (see
    // claimColorScheme()).
    KSharedConfig::openConfig()->reparseConfiguration();
    KSharedConfig::openConfig(m_path)->reparseConfiguration();
#endif

    // QApplication's setters also deliver FontChange and PaletteChange to the
    // existing widgets; QGuiApplication's only update the application
    // default (which Qt Quick reads).
    if (systemFont && *systemFont != QGuiApplication::font()) {
        if (widgetApp)
            QApplication::setFont(*systemFont);
        else
            QGuiApplication::setFont(*systemFont);
    }
    // An app that runs a color scheme its user picked keeps it, as under
    // plasma-integration.
    if (paletteChanged && follows) {
        if (widgetApp)
            QApplication::setPalette(m_palette);
        else
            QGuiApplication::setPalette(m_palette);
    }
    // Then let Qt re-read colorScheme(), icons and the other fonts through
    // its theme-change path.
    QWindowSystemInterface::handleThemeChange();
}

// KDE apps let KColorSchemeManager set their palette. Unless the platform
// theme is Plasma's ("kde") or the application property KDE_COLOR_SCHEME_PATH
// already names a scheme, it applies Breeze or Breeze Dark by colorScheme()
// and points KColorScheme at that file instead of the intide colors. Naming
// kdeglobals itself keeps the manager out and KColorScheme on the file
// (QGnomePlatform sets the property for the same reason).
//
// The manager clears the property again when colorScheme() changes, so this
// runs on every reload. A different path means the user chose a scheme in
// the app (Settings > Color Scheme): returns false and leaves it alone.
bool IntideTheme::claimColorScheme()
{
    static const char property[] = "KDE_COLOR_SCHEME_PATH";
    QCoreApplication *app = QCoreApplication::instance();
    if (!app)
        return true;
    const QString current = app->property(property).toString();
    if (!current.isEmpty() && current != m_path)
        return false;
    app->setProperty(property, m_path);
    return true;
}

// kdeglobals stores QFont::toString() strings, the same keys Plasma's font
// settings write (intide's Settings writes them too). The QFont(QString)
// constructor only takes a family name since Qt 6.12, so parse with fromString.
void IntideTheme::setFonts(const Entries &entries)
{
    const Group general = entries.value(QStringLiteral("General"));
    const auto add = [&](Font type, const char *key) {
        const QString description = general.value(QString::fromLatin1(key));
        QFont font;
        if (description.isEmpty() || !font.fromString(description))
            m_fonts.remove(type);
        else
            m_fonts.insert(type, font);
    };
    add(SystemFont, "font");
    add(MenuFont, "menuFont");
    add(SmallFont, "smallestReadableFont");
    add(FixedFont, "fixed");
}

const QPalette *IntideTheme::palette(Palette type) const
{
    // Menu, toolbar and item view palettes are derived by Qt from this one;
    // overriding them would fight the widgets' own shading.
    return type == SystemPalette ? &m_palette : nullptr;
}

const QFont *IntideTheme::font(Font type) const
{
    const auto it = m_fonts.constFind(type);
    if (it != m_fonts.constEnd())
        return &it.value();
    const auto system = m_fonts.constFind(SystemFont);
    return system != m_fonts.constEnd() ? &system.value() : QGenericUnixTheme::font(type);
}

QVariant IntideTheme::themeHint(ThemeHint hint) const
{
    switch (hint) {
    case StyleNames:
        // intide-union is intide's own Win11 style on top of Union; Qt takes the
        // first name it can create, so this only decides the default.
        return QStringList{QStringLiteral("intide-union"), QStringLiteral("union"),
                           QStringLiteral("Breeze"), QStringLiteral("Fusion")};
    case SystemIconThemeName:
        if (!m_iconTheme.isEmpty())
            return m_iconTheme;
        return QGenericUnixTheme::themeHint(hint);
    default:
        return QGenericUnixTheme::themeHint(hint);
    }
}

#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
Qt::ColorScheme IntideTheme::colorScheme() const
{
    return m_dark ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light;
}
#endif

} // namespace

class IntideThemePlugin final : public QPlatformThemePlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.qt-project.Qt.QPA.QPlatformThemeFactoryInterface.5.1" FILE "platform-theme.json")

public:
    QPlatformTheme *create(const QString &key, const QStringList &paramList) override
    {
        Q_UNUSED(paramList)
        return key == QStringLiteral("intide") ? new IntideTheme() : nullptr;
    }
};

#include "platformtheme.moc"
