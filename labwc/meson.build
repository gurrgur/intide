project(
  'labwc',
  'c',
  version: '0.20.2',
  license: 'GPL-2.0-only',
  meson_version: '>=0.59.0',
  default_options: [
    'c_std=c11',
    'warning_level=2',
  ],
)

add_project_arguments(
  [
    '-DWLR_USE_UNSTABLE',
  ],
  language: 'c',
)

cc = meson.get_compiler('c')

add_project_arguments(cc.get_supported_arguments([
  '-Wundef',
  '-Wlogical-op',
  '-Wmissing-include-dirs',
  '-Wold-style-definition',
  '-Wpointer-arith',
  '-Winit-self',
  '-Wstrict-prototypes',
  '-Wimplicit-fallthrough=2',
  '-Wendif-labels',
  '-Wstrict-aliasing=2',
  '-Woverflow',
  '-Wmissing-prototypes',
  '-Walloca',
  '-Wunused-macros',
  '-Wshadow',

  '-Wno-unused-parameter',
  '-Wno-expansion-to-defined',
]), language: 'c')

version='"@0@"'.format(meson.project_version())
git = find_program('git', native: true, required: false)
if git.found()
  git_commit = run_command([git, 'describe', '--dirty'], check: false)
  if git_commit.returncode() == 0
    version = '"@0@"'.format(git_commit.stdout().strip())
  endif
endif
add_project_arguments('-DLABWC_VERSION=@0@'.format(version), language: 'c')

wlroots = dependency(
  'wlroots-0.20',
  default_options: ['default_library=static', 'examples=false'],
  version: ['>=0.20.1', '<0.21.0'],
)

wlroots_has_xwayland = wlroots.get_variable('have_xwayland') == 'true'
have_libsfdo = not get_option('icon').disabled()

wayland_server = dependency('wayland-server', version: '>=1.22.90')
wayland_protos = dependency('wayland-protocols', version: '>=1.39')
xkbcommon = dependency('xkbcommon')
xcb = dependency('xcb', required: get_option('xwayland'))
xcb_ewmh = dependency('xcb-ewmh', required: get_option('xwayland'))
xcb_icccm = dependency('xcb-icccm', required: get_option('xwayland'))
drm_full = dependency('libdrm', required: wlroots.get_variable('have_drm_backend') == 'true')
drm = drm_full.partial_dependency(compile_args: true, includes: true)
xml2 = dependency('libxml-2.0')
glib = dependency('glib-2.0')
gio = dependency('gio-2.0')
cairo = dependency('cairo')
pangocairo = dependency('pangocairo')
input = dependency('libinput', version: '>=1.26', required: wlroots.get_variable('have_libinput_backend') == 'true')
pixman = dependency('pixman-1')
math = cc.find_library('m')
png = dependency('libpng')
svg = dependency('librsvg-2.0', version: '>=2.46', required: false)
sfdo_basedir = dependency(
  'libsfdo-basedir',
  default_options: ['default_library=static', 'examples=false', 'tests=false'],
  version: '>=0.1.3',
  required: have_libsfdo,
)
sfdo_desktop = dependency(
  'libsfdo-desktop',
  default_options: ['default_library=static', 'examples=false', 'tests=false'],
  version: '>=0.1.3',
  required: have_libsfdo,
)
sfdo_icon = dependency(
  'libsfdo-icon',
  default_options: ['default_library=static', 'examples=false', 'tests=false'],
  version: '>=0.1.3',
  required: have_libsfdo,
)

xwayland = dependency(
  'xwayland',
  version: '>=21.1.9',
  required: get_option('xwayland'),
)

if get_option('xwayland').enabled() and not wlroots_has_xwayland
	error('no wlroots Xwayland support')
endif
if get_option('xwayland').disabled()
	have_xwayland = false
elif not xwayland.found()
	warning('disabling xwayland, requires version >= 21.1.9')
	have_xwayland = false
elif xcb.found() and wlroots_has_xwayland
	have_xwayland = true
else
	have_xwayland = false
endif
conf_data = configuration_data()
conf_data.set10('HAVE_XWAYLAND', have_xwayland)

if get_option('svg').disabled()
  have_rsvg = false
else
  have_rsvg = svg.found()
endif
conf_data.set10('HAVE_RSVG', have_rsvg)

conf_data.set10('HAVE_LIBSFDO', have_libsfdo)

foreach sym : ['LIBINPUT_CONFIG_DRAG_LOCK_ENABLED_STICKY', 'LIBINPUT_CONFIG_3FG_DRAG_ENABLED_3FG']
  has_sym = input.type_name() != 'internal' \
              and cc.has_header_symbol('libinput.h', sym, dependencies: input)
	conf_data.set10('HAVE_' + sym, has_sym)
endforeach

if get_option('static_analyzer').enabled()
  add_project_arguments(['-fanalyzer'], language: 'c')
endif

link_args = []
if get_option('sections').enabled()
  add_project_arguments(['-ffunction-sections'], language: 'c')
  link_args += [
    '-Wl,--gc-sections',
    '-Wl,--print-gc-sections',
  ]
endif

msgfmt = find_program('msgfmt', required: get_option('nls'))
if msgfmt.found()
  source_root = meson.current_source_dir()
  conf_data.set('HAVE_NLS', 1)
  subdir('po')
else
  conf_data.set('HAVE_NLS', 0)
endif

labwc_inc = include_directories('include')

subdir('protocols')

labwc_deps = [
  server_protos,
  wayland_server,
  wlroots,
  xkbcommon,
	xcb_ewmh,
  xcb_icccm,
  xml2,
  glib,
  gio,
  cairo,
  drm,
  pangocairo,
  input,
  pixman,
  math,
  png,
]
if have_rsvg
  labwc_deps += [
    svg,
  ]
endif
if have_libsfdo
  labwc_deps += [
    sfdo_basedir,
    sfdo_desktop,
    sfdo_icon,
  ]
endif

subdir('include')
subdir('src')
subdir('docs')
subdir('clients')

test('wfde-scene-clip', executable('wfde-scene-clip',
  't/wfde-scene-clip.c', dependencies: [wlroots], c_args: ['-UNDEBUG', '-DWLR_PRIVATE=']))

test('wfde-rounded-texture', executable('wfde-rounded-texture',
  't/wfde-rounded-texture.c', dependencies: [wlroots, math],
  c_args: ['-UNDEBUG', '-DWLR_PRIVATE=']), timeout: 120)

test('wfde-antialiased-corners', executable('wfde-antialiased-corners',
  't/wfde-antialiased-corners.c', dependencies: [wlroots, math],
  c_args: ['-UNDEBUG', '-DWLR_PRIVATE=']))

test('wfde-gles2-waits', executable('wfde-gles2-waits',
  't/wfde-gles2-waits.c', dependencies: [wlroots],
  c_args: ['-UNDEBUG', '-DWLR_PRIVATE=']))

overview_gesture_client_header = custom_target('overview-gesture-client-header',
  input: wl_protocol_dir / 'unstable/pointer-gestures/pointer-gestures-unstable-v1.xml',
  output: 'pointer-gestures-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'])
test('wfde-overview-gesture-protocol', executable('wfde-overview-gesture-protocol',
  't/wfde-overview-gesture-protocol.c', overview_gesture_client_header,
  dependencies: [wlroots, wayland_server, dependency('wayland-client')],
  c_args: ['-UNDEBUG', '-DWLR_PRIVATE=']), timeout: 30)

test('wfde-overview-proxy', executable('wfde-overview-proxy',
  't/wfde-overview-proxy.c', dependencies: [wlroots, math],
  c_args: ['-UNDEBUG', '-DWLR_PRIVATE=']), timeout: 120)

test('wfde-fractional-scene', executable('wfde-fractional-scene',
  't/wfde-fractional-scene.c', dependencies: [wlroots, math],
  c_args: ['-UNDEBUG', '-DWLR_PRIVATE=']), timeout: 120)
test('wfde-corner-reuse', executable('wfde-corner-reuse', 't/wfde-corner-reuse.c',
  dependencies: [wlroots, math], c_args: ['-UNDEBUG', '-DWLR_PRIVATE='],
  link_args: ['-Wl,--wrap=wlr_renderer_begin_buffer_pass',
    '-Wl,--wrap=wlr_render_pass_add_texture',
    '-Wl,--wrap=wlr_drm_syncobj_timeline_export_sync_file']), timeout: 120)

# Manual benchmark: serialized CPU+GPU overview card rendering, not presentation cadence.
executable('wfde-overview-render-bench', 't/wfde-overview-render-bench.c',
  dependencies: [wlroots, math], c_args: ['-UNDEBUG', '-DWLR_PRIVATE='],
  build_by_default: false)

# Manual benchmark (not a test): interactive-move frame cost.
executable('wfde-move-bench', 't/wfde-move-bench.c', dependencies: [wlroots, math],
  c_args: ['-UNDEBUG', '-DWLR_PRIVATE='], build_by_default: false)

test('wfde-repaint', executable('wfde-repaint', 't/wfde-repaint.c',
  include_directories: labwc_inc, c_args: ['-UNDEBUG']))

dep_cmocka = dependency('cmocka', required: get_option('test'))
if dep_cmocka.found()
  subdir('t')
endif

labwc_executable = executable(
  meson.project_name(),
  labwc_sources,
  include_directories: [labwc_inc],
  dependencies: labwc_deps,
  install: true,
  link_args: link_args,
)

test('wfde-snapped-borders', executable('wfde-snapped-borders',
  't/wfde-snapped-borders.c', objects: labwc_executable.extract_all_objects(recursive: true),
  include_directories: [labwc_inc, include_directories('src/ssd')], dependencies: labwc_deps,
  c_args: ['-UNDEBUG', '-DWLR_PRIVATE='], link_args: link_args + ['-Wl,--wrap=main']))

test('wfde-fractional-ssd', executable('wfde-fractional-ssd',
  't/wfde-fractional-ssd.c', objects: labwc_executable.extract_all_objects(recursive: true),
  include_directories: [labwc_inc, include_directories('src/ssd')], dependencies: labwc_deps,
  c_args: ['-UNDEBUG', '-DWLR_PRIVATE='], link_args: link_args + ['-Wl,--wrap=main']))

shadow_test = executable('wfde-shadow-corners',
  't/wfde-shadow-corners.c', objects: labwc_executable.extract_all_objects(recursive: true),
  include_directories: labwc_inc, dependencies: labwc_deps,
  c_args: ['-UNDEBUG', '-DWLR_PRIVATE='], link_args: link_args + ['-Wl,--wrap=main'])
shadow_test_env = ['XDG_DATA_HOME=' + meson.current_source_dir() / 't/shadow-data',
  'XDG_CONFIG_HOME=' + meson.current_source_dir() / 't/shadow-config']
test('wfde-shadow-corners', shadow_test, timeout: 240, env: shadow_test_env)
test('wfde-shadow-hard-masks', shadow_test, timeout: 240,
  env: shadow_test_env + ['WFDE_TEST_HARD_ONLY=1'])

test('wfde-window-animation', executable('wfde-window-animation',
  't/wfde-window-animation.c', objects: labwc_executable.extract_all_objects(recursive: true),
  include_directories: labwc_inc, dependencies: labwc_deps,
  c_args: ['-UNDEBUG', '-DWLR_PRIVATE='], link_args: link_args + ['-Wl,--wrap=main']),
  env: ['GSETTINGS_BACKEND=memory'])

install_data('data/labwc.desktop', install_dir: get_option('datadir') / 'wayland-sessions')

install_data('data/labwc-portals.conf', install_dir: get_option('datadir') / 'xdg-desktop-portal')

# Install labwc-session.target so that systemd user services with
# WantedBy=graphical-session.target can be started and stopped in sync
# with a labwc session (see labwc(1) SESSION MANAGEMENT for the opt-in
# autostart/shutdown snippet).
systemd_feat = get_option('systemd-session')
systemd = dependency('systemd', required: systemd_feat)
if systemd.found()
  install_data('data/labwc-session.target',
    install_dir: systemd.get_variable('systemduserunitdir'))
endif

icons = ['labwc-symbolic.svg', 'labwc.svg']
foreach icon : icons
  icon_path = join_paths('data', icon)
  install_data(icon_path, install_dir: get_option('datadir') / 'icons/hicolor/scalable/apps')
endforeach
