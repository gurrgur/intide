// SPDX-License-Identifier: MIT
//
// WFDE's Qt 6 platform theme (QT_QPA_PLATFORMTHEME=wfde).
//
// The palette, fonts and icon theme come from ~/.config/kdeglobals, the file
// wfde/common/qt_theme.py writes and KDE apps read themselves through
// KColorScheme. Sharing that one file is what keeps Qt apps, Qt Quick apps and
// KDE apps on the same colors, so no Plasma desktop (plasma-integration,
// xdg-desktop-portal-kde, plasma-workspace, kwin) has to be installed: this
// plugin only uses QtGui, the file and QtDBus-free file watching.
//
// Qt apps in a KDE session get the same values from plasma-integration; the
// two plugins are interchangeable for wfde's purposes.

#include <QApplication>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QFont>
#include <QGuiApplication>
#include <QHash>
#include <QPalette>
#include <QStringList>
#include <QStyleHints>
#include <QTimer>
#include <QtGlobal>
#include <qpa/qplatformtheme.h>
#include <qpa/qplatformthemeplugin.h>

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

class WfdeTheme final : public QPlatformTheme
{
public:
    WfdeTheme();

    const QPalette *palette(Palette type = SystemPalette) const override;
    const QFont *font(Font type = SystemFont) const override;
    QVariant themeHint(ThemeHint hint) const override;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    Qt::ColorScheme colorScheme() const override;
#endif

private:
    void reload(bool initial);
    void setFonts(const Entries &entries);
    void watch();

    QString m_path;
    QPalette m_palette;
    QHash<int, QFont> m_fonts;
    QString m_iconTheme;
    bool m_dark = false;
    QFileSystemWatcher m_watcher;
    QTimer m_settle;
};

WfdeTheme::WfdeTheme()
    : m_path(kdeglobalsPath())
{
    m_settle.setSingleShot(true);
    m_settle.setInterval(100);
    QObject::connect(&m_settle, &QTimer::timeout, &m_settle, [this] {
        reload(false);
        watch();
    });
    QObject::connect(&m_watcher, &QFileSystemWatcher::fileChanged, &m_settle,
                     [this] { m_settle.start(); });
    QObject::connect(&m_watcher, &QFileSystemWatcher::directoryChanged, &m_settle,
                     [this] { m_settle.start(); });
    reload(true);
    watch();
}

// The shell replaces kdeglobals with rename(), so the file itself disappears
// and has to be watched again; the directory watch covers that gap.
void WfdeTheme::watch()
{
    const QStringList dirs{QFileInfo(m_path).absolutePath()};
    if (m_watcher.directories() != dirs)
        m_watcher.addPaths(dirs);
    if (QFile::exists(m_path) && !m_watcher.files().contains(m_path))
        m_watcher.addPath(m_path);
}

void WfdeTheme::reload(bool initial)
{
    const Entries entries = readKdeglobals(m_path);
    const auto value = [&entries](const char *group, const char *key) {
        return entries.value(QString::fromLatin1(group)).value(QString::fromLatin1(key));
    };
    // Fallbacks are WFDE Light, for a session that has no kdeglobals yet.
    const auto groupColor = [&](const char *group, const char *key, const QColor &fallback) {
        return parseColor(value(group, key), fallback);
    };
    const QColor windowBg = groupColor("Colors:Window", "BackgroundNormal",
                                       groupColor("Colors:View", "BackgroundNormal",
                                                  QColor(0xfa, 0xfa, 0xfb)));
    const QColor windowFg = groupColor("Colors:Window", "ForegroundNormal", QColor(0x32, 0x32, 0x37));
    const QColor windowFgInactive = groupColor("Colors:Window", "ForegroundInactive", windowFg);
    const QColor viewBg = groupColor("Colors:View", "BackgroundNormal", QColor(0xff, 0xff, 0xff));
    const QColor viewFg = groupColor("Colors:View", "ForegroundNormal", windowFg);
    const QColor viewFgInactive = groupColor("Colors:View", "ForegroundInactive", windowFgInactive);
    const QColor buttonBg = groupColor("Colors:Button", "BackgroundNormal", QColor(0xef, 0xef, 0xf0));
    const QColor buttonFg = groupColor("Colors:Button", "ForegroundNormal", windowFg);
    const QColor buttonFgInactive = groupColor("Colors:Button", "ForegroundInactive", windowFgInactive);
    const QColor selectionBg = groupColor("Colors:Selection", "BackgroundNormal", QColor(0x35, 0x84, 0xe4));
    const QColor selectionFg = groupColor("Colors:Selection", "ForegroundNormal", QColor(0xff, 0xff, 0xff));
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
    palette.setColor(QPalette::BrightText, groupColor("Colors:Button", "ForegroundNegative", QColor(Qt::red)));
    palette.setColor(QPalette::Highlight, selectionBg);
    palette.setColor(QPalette::HighlightedText, selectionFg);
    palette.setColor(QPalette::ToolTipBase, tooltipBg);
    palette.setColor(QPalette::ToolTipText, tooltipFg);
    palette.setColor(QPalette::Link, groupColor("Colors:View", "ForegroundLink", windowFg));
    palette.setColor(QPalette::LinkVisited, groupColor("Colors:View", "ForegroundVisited", viewFg));
    palette.setColor(QPalette::PlaceholderText, viewFgInactive);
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

    if (initial)
        return; // Qt applies the platform theme palette and font itself at startup.
    // QApplication keeps the widget-specific palettes in sync; a Qt Quick app
    // has only the QGuiApplication palette.
    if (auto *app = qobject_cast<QApplication *>(QCoreApplication::instance())) {
        if (paletteChanged)
            app->setPalette(m_palette);
    } else if (paletteChanged) {
        QGuiApplication::setPalette(m_palette);
    }
    if (const QFont *systemFont = font(SystemFont))
        QGuiApplication::setFont(*systemFont);
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    QGuiApplication::styleHints()->setColorScheme(m_dark ? Qt::ColorScheme::Dark
                                                        : Qt::ColorScheme::Light);
#endif
}

// kdeglobals stores QFont::toString() strings, the same keys Plasma's font
// settings write (wfde's Settings writes them too). The QFont(QString)
// constructor only takes a family name since Qt 6.12, so parse with fromString.
void WfdeTheme::setFonts(const Entries &entries)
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

const QPalette *WfdeTheme::palette(Palette type) const
{
    // Menu, toolbar and item view palettes are derived by Qt from this one;
    // overriding them would fight the widgets' own shading.
    return type == SystemPalette ? &m_palette : nullptr;
}

const QFont *WfdeTheme::font(Font type) const
{
    const auto it = m_fonts.constFind(type);
    if (it != m_fonts.constEnd())
        return &it.value();
    const auto system = m_fonts.constFind(SystemFont);
    return system != m_fonts.constEnd() ? &system.value() : nullptr;
}

QVariant WfdeTheme::themeHint(ThemeHint hint) const
{
    switch (hint) {
    case StyleNames:
        // wfde-union is wfde's own Win11 style on top of Union; Qt takes the
        // first name it can create, so this only decides the default.
        return QStringList{QStringLiteral("wfde-union"), QStringLiteral("union"),
                           QStringLiteral("Breeze"), QStringLiteral("Fusion")};
    case SystemIconThemeName:
        if (!m_iconTheme.isEmpty())
            return m_iconTheme;
        return QPlatformTheme::themeHint(hint);
    default:
        return QPlatformTheme::themeHint(hint);
    }
}

#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
Qt::ColorScheme WfdeTheme::colorScheme() const
{
    return m_dark ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light;
}
#endif

} // namespace

class WfdeThemePlugin final : public QPlatformThemePlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.qt-project.Qt.QPA.QPlatformThemeFactoryInterface.5.1" FILE "platform-theme.json")

public:
    QPlatformTheme *create(const QString &key, const QStringList &paramList) override
    {
        Q_UNUSED(paramList)
        return key == QStringLiteral("wfde") ? new WfdeTheme() : nullptr;
    }
};

#include "platformtheme.moc"
