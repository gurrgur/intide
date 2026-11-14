native_paths = configuration_data()
native_paths.set('labwc_helper', libexecdir / 'wfde-labwc-helper')
native_paths.set('display_helper', libexecdir / 'wfde-display-helper')
configure_file(input: 'paths.py.in', output: '_native_paths.py',
  configuration: native_paths, install_dir: python.get_install_dir() / 'wfde' / 'common')
scanner = find_program('wayland-scanner')
protocol = files('protocols/wlr-foreign-toplevel-management-unstable-v1.xml')
protocol_header = custom_target('foreign-toplevel-header', input: protocol,
  output: 'foreign-toplevel.h', command: [scanner, 'client-header', '@INPUT@', '@OUTPUT@'])
protocol_code = custom_target('foreign-toplevel-code', input: protocol,
  output: 'foreign-toplevel.c', command: [scanner, 'private-code', '@INPUT@', '@OUTPUT@'])
executable('wfde-labwc-helper', 'labwc-helper.c', protocol_header, protocol_code,
  dependencies: [dependency('wayland-client'), dependency('json-c')],
  install: true, install_dir: libexecdir)
