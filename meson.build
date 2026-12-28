project('intide', 'c', 'cpp',
    version: '0.1.5',
    license: 'MIT',
    meson_version: '>=0.61.0',
    default_options: ['cpp_std=c++17', 'warning_level=2', 'buildtype=release'])

prefix      = get_option('prefix')
bindir      = prefix / get_option('bindir')
datadir     = prefix / get_option('datadir')
libexecdir  = prefix / 'lib' / 'intide'
pkgdatadir  = datadir / 'intide'

fs = import('fs')
python = import('python').find_installation('python3')
subdir('native')
subdir('native/display')

test_env = environment()
test_env.set('PYTHONPATH', meson.project_source_root())
foreach check : ['labwc_backend', 'labwc_config', 'labwc_overview', 'labwc_settings', 'session_env', 'labwc_session', 'session_lifetime',
                 'display_backend', 'display_native', 'display_labwc', 'labwc_frames', 'labwc_frames_ui', 'shell_icons', 'icon_theme', 'icon_default', 'theme_fallback',
                 'union_style']
    test(check, python, args: [meson.project_source_root() / 'tests' / ('test_' + check + '.py')],
         env: test_env, timeout: 120)
endforeach

qt6_plugindir = prefix / get_option('libdir') / 'qt6' / 'plugins'
qtwidgets = dependency('qt6', modules: ['Widgets'], required: false)
if qtwidgets.found()
    qt = import('qt6')
    intide_union = shared_module('intide-union', 'theme/qt-style.cpp',
                               qt.compile_moc(sources: 'theme/qt-style.cpp', dependencies: qtwidgets),
                               dependencies: qtwidgets, install: true, install_dir: qt6_plugindir / 'styles')
    qt_style_test = executable('qt-style-test', 'tests/qt-style.cpp',
                               qt.compile_moc(sources: 'tests/qt-style.cpp', dependencies: qtwidgets),
                               dependencies: qtwidgets)
    test('qt-style', qt_style_test, args: [intide_union], env: ['QT_QPA_PLATFORM=offscreen', 'UNION_STYLE_NAME=breeze'])

    # intide's Qt platform theme keeps Qt apps on the kdeglobals palette without
    # plasma-integration. QPlatformTheme and QGenericUnixTheme (Qt's tray) only
    # exist in Qt's versioned private include dirs, which no distribution
    # exposes through pkg-config metadata.
    qt6_includedir = qtwidgets.get_variable(pkgconfig: 'includedir', default_value: '')
    qt6_private_incs = []
    foreach module : ['QtGui', 'QtCore']
        qt6_module_dir = qt6_includedir / module / qtwidgets.version()
        qt6_private_incs += [qt6_module_dir, qt6_module_dir / module]
    endforeach
    if fs.is_dir(qt6_includedir / 'QtGui' / qtwidgets.version())
        qt6_qpa_inc = include_directories(qt6_private_incs)
        # KConfigCore lets the plugin make KDE code in the app re-read
        # kdeglobals after a change; without it KDE apps keep parts of the old
        # colors until they are restarted.
        kconfig = dependency('KF6Config', method: 'cmake', modules: ['KF6::ConfigCore'], required: false)
        platform_theme_deps = [qtwidgets]
        platform_theme_args = []
        if kconfig.found()
            platform_theme_deps += kconfig
            platform_theme_args += '-DINTIDE_HAVE_KCONFIG'
        else
            warning('KF6Config not found: running KDE apps will not fully follow color scheme changes')
        endif
        intide_platform_theme = shared_module('intide-platformtheme', 'theme/platformtheme.cpp',
                                            qt.compile_moc(sources: 'theme/platformtheme.cpp',
                                                           dependencies: qtwidgets),
                                            dependencies: platform_theme_deps, cpp_args: platform_theme_args,
                                            include_directories: qt6_qpa_inc,
                                            install: true, install_dir: qt6_plugindir / 'platformthemes')
        # QtDBus only for the test: it stands up a stub StatusNotifierWatcher host.
        qt6_dbus_test = dependency('qt6', modules: ['Widgets', 'DBus'])
        platform_theme_test = executable('platform-theme-test', 'tests/platform-theme.cpp',
                                         qt.compile_moc(sources: 'tests/platform-theme.cpp',
                                                        dependencies: qt6_dbus_test),
                                         dependencies: [qt6_dbus_test, platform_theme_deps],
                                         cpp_args: platform_theme_args, include_directories: qt6_qpa_inc)
        test('platform-theme', platform_theme_test, args: [intide_platform_theme],
             env: ['QT_QPA_PLATFORM=offscreen'])
    else
        warning('Qt 6 private headers not found, the Qt platform theme plugin is not built')
    endif
endif

conf = configuration_data()
conf.set('bindir', bindir)
conf.set('datadir', pkgdatadir)
conf.set('union_styledir', datadir / 'union' / 'styles')
conf.set('qt6_plugindir', qt6_plugindir)
conf.set('pkgdatadir', pkgdatadir)
conf.set('libexecdir', libexecdir)
conf.set('polkit_agent', get_option('polkit_agent'))
conf.set('python', python.full_path())

# Python package
install_subdir('intide', install_dir: python.get_install_dir(), exclude_directories: [
    '__pycache__', 'common/__pycache__', 'services/__pycache__',
    'shell/__pycache__', 'settings/__pycache__', 'settings/pages/__pycache__'])

# Rust programs: the shell, the lock screen and the session helper
cargo = find_program('cargo')
rust_programs = custom_target('rust-programs',
    output: ['intide-shell', 'intide-lock', 'intide-helper'],
    command: [files('tools/cargo-build.sh'), meson.project_source_root(), meson.current_build_dir(),
              pkgdatadir, libexecdir, 'intide-shell', 'intide-lock', 'intide-helper'],
    console: true, build_by_default: true, build_always_stale: true,
    install: true, install_dir: [bindir, bindir, libexecdir])

# Programs
foreach prog : ['intide-settings', 'intide-session', 'intide-mousepad']
    configure_file(input: 'bin' / prog, output: prog, configuration: conf,
                   install: true, install_dir: bindir, install_mode: 'rwxr-xr-x')
endforeach
install_data('bin/intide-ctl', install_dir: bindir, install_mode: 'rwxr-xr-x')
install_data('bin/intide-perf', install_dir: bindir, install_mode: 'rwxr-xr-x')
install_data('session/intide-session-start', install_dir: libexecdir, install_mode: 'rwxr-xr-x')

# Data
install_data('data/shell.css', 'data/shell-dark.css', 'data/shell-light.css', 'data/settings.css',
             'data/gtk3-mousepad.css', 'data/chromium.css', 'data/gtk3-session.css', 'data/gtk4-session.css',
             'data/mozilla-chrome.css',
             install_dir: pkgdatadir)
install_subdir('data/icons', install_dir: pkgdatadir)
install_subdir('data/backgrounds', install_dir: pkgdatadir)
install_subdir('data/caption-icons', install_dir: pkgdatadir)
install_data('data/color-schemes/IntideLight.colors', 'data/color-schemes/IntideDark.colors',
             install_dir: datadir / 'color-schemes')
install_subdir('data/union/styles/intide-win11', install_dir: datadir / 'union' / 'styles')
install_subdir('data/union/icons/hicolor', install_dir: datadir / 'icons')
install_subdir('data/icon-themes/Intide', install_dir: datadir / 'icons')
install_subdir('data/icon-themes/Intide-Dark', install_dir: datadir / 'icons')
install_subdir('data/icon-themes/Intide/symbolic', install_dir: datadir / 'icons/Intide-Dark')
# Color icons, see tools/icon-theme/build.py
install_symlink('papirus', pointing_to: '../Papirus', install_dir: datadir / 'icons/Intide')
install_symlink('papirus', pointing_to: '../Papirus-Dark', install_dir: datadir / 'icons/Intide-Dark')
meson.add_install_script(python, files('tools/icon-theme/install_plain.py'), datadir / 'icons')
install_subdir('data/labwc/themes', install_dir: datadir)
install_data('data/labwc/rc.xml', install_dir: pkgdatadir / 'labwc')
install_data('data/libinput/90-intide-tablet.quirks', install_dir: datadir / 'libinput')
configure_file(input: 'data/labwc/autostart', output: 'autostart', configuration: conf,
               install: true, install_dir: pkgdatadir / 'labwc', install_mode: 'rw-r--r--')
install_data('data/10_intide.gschema.override', install_dir: datadir / 'glib-2.0' / 'schemas')
import('gnome').post_install(glib_compile_schemas: true)
install_data('data/org.intide.Settings.desktop', install_dir: datadir / 'applications')

# Session
install_data('session/intide.desktop', install_dir: datadir / 'wayland-sessions')
install_data('session/intide-portals.conf', install_dir: datadir / 'xdg-desktop-portal')
unitdir = get_option('systemd_user_unit_dir')
if unitdir == ''
    unitdir = prefix / 'lib' / 'systemd' / 'user'
endif
install_data('session/systemd/intide-session.target', install_dir: unitdir)
# A script, not install_data: meson turns the backslash in \x2d into a path separator.
meson.add_install_script('sh', '-c', 'for u in "$@"; do install -Dm644 "$MESON_SOURCE_ROOT/session/systemd/skip-in-intide.conf" "$DESTDIR$0/$u.d/intide.conf" || exit; done',
                         unitdir, 'app-xiccd@autostart.service', 'app-light\\x2dlocker@autostart.service')
foreach unit : ['intide-shell.service', 'intide-polkit-agent.service', 'intide-kanshi.service']
    configure_file(input: 'session/systemd' / unit, output: unit,
                   configuration: conf, install: true, install_dir: unitdir)
endforeach
