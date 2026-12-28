// SPDX-License-Identifier: MIT
//
// Tests intide's Qt platform theme plugin against a real kdeglobals, including
// the live reload the shell relies on for the light/dark switch.
#include <QApplication>
#include <QColor>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFont>
#include <QGraphicsScene>
#include <QDBusConnection>
#include <QPalette>
#include <QPluginLoader>
#include <QProcess>
#include <QStyleHints>
#include <QTemporaryDir>
#include <QThread>

#include <cstdio>
#include <QTimer>

#include <functional>
#include <qpa/qplatformsystemtrayicon.h>
#include <qpa/qplatformtheme.h>
#include <qpa/qplatformthemeplugin.h>
#ifdef INTIDE_HAVE_KCONFIG
#include <KConfigGroup>
#include <KSharedConfig>
#endif

namespace {

const char *light = R"([Colors:Window]
BackgroundNormal=250,250,251
ForegroundNormal=50,50,55
ForegroundInactive=130,130,135

[Colors:View]
BackgroundNormal=255,255,255
BackgroundAlternate=244,244,246
ForegroundNormal=38,38,43
ForegroundInactive=132,132,137
ForegroundLink=29,107,209
ForegroundVisited=129,61,156

[Colors:Button]
BackgroundNormal=239,239,240
ForegroundNormal=50,50,55
ForegroundInactive=130,130,135
ForegroundNegative=192,28,28

[Colors:Selection]
BackgroundNormal=53,132,228
ForegroundNormal=16,16,16
ForegroundInactive=210,228,252

[Colors:Tooltip]
BackgroundNormal=255,255,255
ForegroundNormal=38,38,43

[General]
ColorScheme=IntideLight
font=Noto Sans,10,-1,5,400,0,0,0,0,0,0,0,0,0,0,1
menuFont=Noto Sans,10,-1,5,600,0,0,0,0,0,0,0,0,0,0,1
smallestReadableFont=Noto Sans,8,-1,5,400,0,0,0,0,0,0,0,0,0,0,1
fixed=Noto Mono,10,-1,5,400,0,0,0,1,0,0,0,0,0,0,1

[Icons]
Theme=breeze
)";

const char *dark = R"([Colors:Window]
BackgroundNormal=32,32,36
ForegroundNormal=255,255,255
ForegroundInactive=156,156,158

[Colors:View]
BackgroundNormal=24,24,27
BackgroundAlternate=34,34,38
ForegroundNormal=255,255,255
ForegroundInactive=156,156,158

[Colors:Button]
BackgroundNormal=56,56,60
ForegroundNormal=255,255,255

[Colors:Selection]
BackgroundNormal=53,132,228
ForegroundNormal=255,255,255

[General]
ColorScheme=IntideDark
font=Noto Sans,13,-1,5,400,0,0,0,0,0,0,0,0,0,0,1

[Icons]
Theme=Papirus-Dark
)";

// Stands in for intide-shell's StatusNotifierWatcher: Qt's DBus tray is only
// offered while a host is registered.
class StubWatcher : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.StatusNotifierWatcher")
    Q_PROPERTY(bool IsStatusNotifierHostRegistered READ hostRegistered)

public:
    bool hostRegistered() const { return true; }
};

QString startSessionBus()
{
    QProcess daemon;
    daemon.start(QStringLiteral("dbus-daemon"), {QStringLiteral("--session"),
                 QStringLiteral("--print-address=1"), QStringLiteral("--fork")});
    if (!daemon.waitForStarted(5000) || !daemon.waitForFinished(5000))
        return {};
    return QString::fromUtf8(daemon.readAllStandardOutput()).trimmed();
}

bool writeKdeglobals(const QString &path, const char *contents)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    file.write(contents);
    return file.flush();
}

bool waitFor(std::function<bool()> condition)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 3000) {
        if (condition())
            return true;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(10);
    }
    return condition();
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: platform-theme-test <plugin.so>\n");
        return 1;
    }
#define CHECK(condition)                                                                            \
    do {                                                                                            \
        if (!(condition)) {                                                                         \
            fprintf(stderr, "platform-theme-test: failed: %s (line %d)\n", #condition, __LINE__);   \
            return 1;                                                                                \
        }                                                                                            \
    } while (0)

    QTemporaryDir config;
    CHECK(config.isValid());
    const QString path = config.path() + QStringLiteral("/kdeglobals");
    CHECK(writeKdeglobals(path, light));

    // Before the platform theme reads it, as the session would.
    qputenv("XDG_CONFIG_HOME", config.path().toLocal8Bit());
    // A private bus keeps the tray check away from the developer's session.
    const QString bus = startSessionBus();
    CHECK(!bus.isEmpty());
    qputenv("DBUS_SESSION_BUS_ADDRESS", bus.toLocal8Bit());
    // The plugin under test is created below; an installed copy selected by
    // the developer's session would watch the same file and race it.
    qunsetenv("QT_QPA_PLATFORMTHEME");
    QApplication app(argc, argv);

    QPluginLoader loader(QString::fromLocal8Bit(argv[1]));
    auto *plugin = qobject_cast<QPlatformThemePlugin *>(loader.instance());
    CHECK(plugin);
    CHECK(!plugin->create(QStringLiteral("kde"), QStringList())); // Only intide's own key.
    QScopedPointer<QPlatformTheme> theme(plugin->create(QStringLiteral("intide"), QStringList()));
    CHECK(theme);

    // The file watcher starts once the application event dispatcher exists.
    QCoreApplication::processEvents();

    // KDE apps' KColorSchemeManager must not swap in Breeze: the property
    // names kdeglobals as the scheme, so KColorScheme reads the same colors.
    const char *schemePath = "KDE_COLOR_SCHEME_PATH";
    CHECK(app.property(schemePath).toString() == path);
#ifdef INTIDE_HAVE_KCONFIG
    const auto kdeColor = [&](const QString &file) {
        return KSharedConfig::openConfig(file)->group(QStringLiteral("Colors:Window"))
            .readEntry("BackgroundNormal", QString());
    };
    CHECK(kdeColor(QString()) == QStringLiteral("250,250,251"));
    CHECK(kdeColor(path) == QStringLiteral("250,250,251"));
    // Held like KColorScheme holds them, so the caches stay alive.
    const KSharedConfig::Ptr defaultConfig = KSharedConfig::openConfig();
    const KSharedConfig::Ptr pathConfig = KSharedConfig::openConfig(path);
#endif

    const QPalette *palette = theme->palette();
    CHECK(palette);
    CHECK(palette->color(QPalette::Window) == QColor(250, 250, 251));
    CHECK(palette->color(QPalette::WindowText) == QColor(50, 50, 55));
    CHECK(palette->color(QPalette::Base) == QColor(255, 255, 255));
    CHECK(palette->color(QPalette::AlternateBase) == QColor(244, 244, 246));
    CHECK(palette->color(QPalette::Button) == QColor(239, 239, 240));
    CHECK(palette->color(QPalette::BrightText) == QColor(Qt::white));
    // KColorScheme's 3D shades and accent role, not QPalette's black defaults.
    CHECK(palette->color(QPalette::Light) != QColor(Qt::black));
    CHECK(palette->color(QPalette::Shadow) != QColor(Qt::black));
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    CHECK(palette->color(QPalette::Accent) == QColor(53, 132, 228));
#endif
    CHECK(palette->color(QPalette::Highlight) == QColor(53, 132, 228));
    // The scheme's dark text is for pale list items, not for the accent color.
    CHECK(palette->color(QPalette::HighlightedText) == QColor(255, 255, 255));
    CHECK(palette->color(QPalette::ToolTipBase) == QColor(255, 255, 255));
    CHECK(palette->color(QPalette::Link) == QColor(29, 107, 209));
    CHECK(palette->color(QPalette::LinkVisited) == QColor(129, 61, 156));
    CHECK(palette->color(QPalette::PlaceholderText) == QColor(132, 132, 137));
    CHECK(palette->color(QPalette::Disabled, QPalette::Text) == QColor(132, 132, 137));
    CHECK(palette->color(QPalette::Disabled, QPalette::HighlightedText) == QColor(210, 228, 252));
    // Derived palettes keep Qt's own shading.
    CHECK(!theme->palette(QPlatformTheme::MenuPalette));

    const QFont *system = theme->font(QPlatformTheme::SystemFont);
    CHECK(system && system->family() == QStringLiteral("Noto Sans"));
    // Qt caches its own default before consulting the platform theme; creating
    // the theme must still put the configured font into QGuiApplication.
    CHECK(QGuiApplication::font().family() == system->family());
    CHECK(QGuiApplication::font().pointSizeF() == system->pointSizeF());
    const QFont *menu = theme->font(QPlatformTheme::MenuFont);
    CHECK(menu && menu->weight() > system->weight());
    const QFont *small = theme->font(QPlatformTheme::SmallFont);
    CHECK(small && small->pointSizeF() < system->pointSizeF());
    const QFont *fixed = theme->font(QPlatformTheme::FixedFont);
    CHECK(fixed && fixed->fixedPitch());
    // Roles intide does not write fall back to the interface font.
    CHECK(theme->font(QPlatformTheme::MessageBoxFont) == system);
    CHECK(theme->font(QPlatformTheme::SystemFont)->family() != QStringLiteral("Noto Mono"));

    CHECK(theme->themeHint(QPlatformTheme::SystemIconThemeName).toString() == QStringLiteral("breeze"));

    // The theme must hand Qt the StatusNotifierItem tray implementation. Without
    // it QSystemTrayIcon::isSystemTrayAvailable() is false and applications such
    // as CoreCtrl never minimize to the tray (they show a window instead).
    QDBusConnection session = QDBusConnection::sessionBus();
    CHECK(session.isConnected());
    StubWatcher watcher;
    CHECK(session.registerService(QStringLiteral("org.kde.StatusNotifierWatcher")));
    CHECK(session.registerObject(QStringLiteral("/StatusNotifierWatcher"), &watcher,
                                 QDBusConnection::ExportAllProperties));
    {
        QScopedPointer<QPlatformSystemTrayIcon> tray(theme->createPlatformSystemTrayIcon());
        CHECK(tray);
    }
    session.unregisterObject(QStringLiteral("/StatusNotifierWatcher"));
    CHECK(theme->themeHint(QPlatformTheme::StyleNames).toStringList().value(0)
          == QStringLiteral("intide-union"));
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    CHECK(theme->colorScheme() == Qt::ColorScheme::Light);
#endif

    // The shell replaces the scheme at runtime; running widgets must follow.
    // Graphics scenes only hear about a new font through QApplication::setFont
    // (Dolphin's item views are scenes and kept their old font otherwise).
    QGraphicsScene scene;
    CHECK(scene.font().pointSizeF() == 10);
    CHECK(writeKdeglobals(path, dark));
    CHECK(waitFor([&] { return app.palette().color(QPalette::Window) == QColor(32, 32, 36); }));
    CHECK(QApplication::font().pointSizeF() == 13);
    CHECK(waitFor([&] { return scene.font().pointSizeF() == 13; }));
    CHECK(app.palette().color(QPalette::WindowText) == QColor(255, 255, 255));
    CHECK(app.palette().color(QPalette::Highlight) == QColor(53, 132, 228));
#ifdef INTIDE_HAVE_KCONFIG
    // KDE code reads the new colors as soon as Qt announces the change.
    CHECK(kdeColor(QString()) == QStringLiteral("32,32,36"));
    CHECK(kdeColor(path) == QStringLiteral("32,32,36"));
#endif
    CHECK(theme->themeHint(QPlatformTheme::SystemIconThemeName).toString()
          == QStringLiteral("Papirus-Dark"));
    // The dark scheme has no menuFont: the role falls back instead of going stale.
    CHECK(theme->font(QPlatformTheme::MenuFont) == theme->font(QPlatformTheme::SystemFont));
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    CHECK(theme->colorScheme() == Qt::ColorScheme::Dark);
#endif

    // A scheme the user picked in the app (KColorSchemeManager sets its path)
    // keeps its palette; fonts and icons still follow.
    const QString picked = config.path() + QStringLiteral("/Mine.colors");
    app.setProperty(schemePath, picked);
    CHECK(writeKdeglobals(path, light));
    CHECK(waitFor([&] {
        return theme->themeHint(QPlatformTheme::SystemIconThemeName).toString() == QStringLiteral("breeze");
    }));
    QCoreApplication::processEvents();
    CHECK(app.palette().color(QPalette::Window) == QColor(32, 32, 36));
    CHECK(QApplication::font().pointSizeF() == 10);
    CHECK(app.property(schemePath).toString() == picked);
    // Back to the default scheme (the manager clears the property).
    app.setProperty(schemePath, QString());

    // A missing kdeglobals must not crash, and intide's light default returns.
    QFile::remove(path);
    CHECK(waitFor([&] { return app.palette().color(QPalette::Window) == QColor(249, 249, 249); }));
    return 0;
#undef CHECK
}

#include "platform-theme.moc"
