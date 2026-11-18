wayfire  = dependency('wayfire')
wlroots  = dependency('wlroots-0.20', required: false)
if not wlroots.found()
    wlroots = dependency('wlroots-0.19')
endif
wfconfig = dependency('wf-config')
glm      = dependency('glm', fallback: ['glm', 'glm_dep'])
cairo    = dependency('cairo')
pango    = dependency('pango')
pangocairo = dependency('pangocairo')
rsvg     = dependency('librsvg-2.0')
glib     = dependency('glib-2.0')
gio      = dependency('gio-2.0')
giounix  = dependency('gio-unix-2.0')

plugin_deps = [wayfire, wlroots, wfconfig, glm]
text_deps = [cairo, pango, pangocairo]

plugin_args = ['-DWLR_USE_UNSTABLE', '-DWAYFIRE_PLUGIN', '-Wno-unused-parameter']
# GNU unique symbols make dlclose() a no-op, so a rebuilt plugin could not be reloaded.
plugin_args += meson.get_compiler('cpp').get_supported_arguments(['-fno-gnu-unique'])

plugindir   = get_option('wayfire_plugindir')
metadatadir = get_option('wayfire_metadatadir')
if plugindir == ''
    plugindir = wayfire.get_variable(pkgconfig: 'plugindir')
endif
if metadatadir == ''
    metadatadir = wayfire.get_variable(pkgconfig: 'metadatadir')
endif
# Absolute paths are part of the managed backend/launcher contract.
fs = import('fs')
if not fs.is_absolute(plugindir)
    plugindir = prefix / plugindir
endif
if not fs.is_absolute(metadatadir)
    metadatadir = prefix / metadatadir
endif

# Backend is distinct from the ordinary libwfde.so plugin. Use its absolute path with -B.
managed_policy = custom_target('managed-policy.hpp',
    input: '../data/wayfire.ini',
    output: 'managed-policy.hpp',
    command: [python, files('config-backend/generate-policy.py'), '@INPUT@', '@OUTPUT@'])
backend_args = plugin_args + [
    '-DWFDE_PLUGIN_DIR="' + plugindir + '"',
    '-DWFDE_METADATA_DIR="' + metadatadir + '"',
    '-DWFDE_STOCK_METADATA_DIR="' + wayfire.get_variable(pkgconfig: 'metadatadir') + '"',
    '-DWFDE_SYSTEM_DEFAULTS="' + wayfire.get_variable(pkgconfig: 'sysconfdir') / 'wayfire/defaults.ini' + '"']
shared_module('wfde-config-backend', ['config-backend/backend.cpp', managed_policy],
    cpp_args: backend_args,
    dependencies: plugin_deps,
    install: true,
    install_dir: plugindir)

managed_policy_test = executable('managed-config-policy-test',
    ['config-backend/policy-test.cpp', managed_policy],
    dependencies: wfconfig,
    cpp_args: ['-UNDEBUG'])
test('managed-config-policy', managed_policy_test)
install_data('config-backend/LICENSE.wayfire',
    install_dir: get_option('datadir') / 'licenses' / 'wfde', rename: 'Wayfire-config-backend')

# wlroots' xdg-shell header (restore-size.hpp) needs the generated server protocol header.
wayland_scanner = find_program(dependency('wayland-scanner', native: true).get_variable(pkgconfig: 'wayland_scanner'))
xdg_shell_header = custom_target('xdg-shell-protocol.h',
    input: dependency('wayland-protocols').get_variable(pkgconfig: 'pkgdatadir') / 'stable/xdg-shell/xdg-shell.xml',
    output: 'xdg-shell-protocol.h',
    command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'])

shared_module('wfde',
    ['src/wfde.cpp', xdg_shell_header],
    cpp_args: plugin_args,
    dependencies: plugin_deps + [pangocairo, giounix],
    install: true,
    install_dir: plugindir)

# Keep module targets here so all libraries land in build/plugin.
shared_module('snapping', ['snapping/src/snapping.cpp', 'snapping/src/move-drag-interface.cpp'],
    cpp_args: plugin_args,
    gnu_symbol_visibility: 'hidden',
    dependencies: plugin_deps,
    install: true,
    install_dir: plugindir)

shared_module('kinetic', ['kinetic/src/kinetic.cpp', 'kinetic/src/nodes.cpp'],
    cpp_args: plugin_args,
    dependencies: plugin_deps,
    install: true,
    install_dir: plugindir)

shared_module('edge-clamp', 'edge-clamp/src/edge-clamp.cpp',
    cpp_args: plugin_args,
    dependencies: plugin_deps,
    install: true,
    install_dir: plugindir)

shared_module('overview', ['overview/src/overview.cpp', 'overview/src/stage.cpp'],
    cpp_args: plugin_args,
    dependencies: plugin_deps + text_deps,
    install: true,
    install_dir: plugindir)

shared_module('alttab',
    ['alttab/src/alttab.cpp', 'alttab/src/layout.cpp', 'alttab/src/panel-node.cpp',
     'alttab/src/thumbnail.cpp', 'alttab/src/painter.cpp', 'alttab/src/icons.cpp',
     'alttab/src/rounded.cpp', 'alttab/src/shadow.cpp'],
    cpp_args: plugin_args,
    dependencies: plugin_deps + text_deps + [rsvg, glib],
    install: true,
    install_dir: plugindir)

# wlroots' layer-shell header needs this generated server protocol header.
layer_shell_header = custom_target('wlr-layer-shell-unstable-v1-protocol.h',
    input: 'menu-focus/protocol/wlr-layer-shell-unstable-v1.xml',
    output: 'wlr-layer-shell-unstable-v1-protocol.h',
    command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'])

splash_logo = custom_target('splash-logo.hpp',
    input: '../data/icons/hicolor/scalable/actions/wfde-logo-dark.svg',
    output: 'splash-logo.hpp',
    command: [python, '-c',
        'from pathlib import Path; import sys; print(\'constexpr char splash_logo[] = R"svg(\' + Path(sys.argv[1]).read_text(encoding="utf-8") + \')svg";\')',
        '@INPUT@'],
    capture: true)
shared_module('wfde-splash', ['wfde-splash/splash.cpp', splash_logo, layer_shell_header],
    cpp_args: plugin_args,
    dependencies: plugin_deps + text_deps + [rsvg],
    install: true,
    install_dir: plugindir)

shared_module('menu-focus', ['menu-focus/src/menu-focus.cpp', layer_shell_header],
    cpp_args: plugin_args,
    dependencies: plugin_deps,
    install: true,
    install_dir: plugindir)

shared_module('windeco',
    ['windeco/src/windeco.cpp', 'windeco/src/deco-node.cpp', 'windeco/src/style.cpp',
     'windeco/src/painter.cpp', 'windeco/src/icons.cpp', 'windeco/src/darkmode.cpp'],
    cpp_args: plugin_args,
    dependencies: plugin_deps + text_deps + [rsvg, glib, gio],
    install: true,
    install_dir: plugindir)

snapping_geometry_test = executable('snapping-geometry-test', 'snapping/tests/geometry-test.cpp',
    include_directories: include_directories('snapping/src'))
test('snapping-geometry', snapping_geometry_test)

curves_test = executable('curves-test', 'kinetic/tests/curves-test.cpp',
    include_directories: include_directories('kinetic/src'))
test('curves', curves_test)

layout_test = executable('layout-test', ['alttab/tests/layout-test.cpp', 'alttab/src/layout.cpp'],
    cpp_args: plugin_args,
    include_directories: include_directories('alttab/src'),
    dependencies: [wayfire.partial_dependency(compile_args: true, includes: true),
                   wlroots.partial_dependency(compile_args: true, includes: true)])
test('layout', layout_test)

shadow_test = executable('shadow-test', ['alttab/tests/shadow-test.cpp', 'alttab/src/shadow.cpp'],
    include_directories: include_directories('alttab/src'),
    dependencies: [cairo])
test('alttab-shadow', shadow_test)

output_config_test = executable('test-output-config', '../tests/test_output_config.cpp',
    cpp_args: plugin_args,
    dependencies: plugin_deps)
test('output-config', output_config_test)

install_data('metadata/wfde.xml', 'metadata/kinetic.xml', 'metadata/edge-clamp.xml',
    'metadata/overview.xml', 'metadata/alttab.xml', 'metadata/menu-focus.xml',
    'metadata/windeco.xml', 'metadata/snapping.xml', 'metadata/wfde-splash.xml', install_dir: metadatadir)
install_data('snapping/LICENSE.wayfire',
    install_dir: get_option('datadir') / 'licenses' / 'wfde', rename: 'Wayfire-snapping')
