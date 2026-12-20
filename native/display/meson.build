# Standalone output watchdog; no dependency on shell helper internals.
display_scanner = find_program('wayland-scanner')
display_xml = files('wlr-output-management-unstable-v1.xml')
display_header = custom_target('display-output-management-header', input: display_xml,
  output: 'wlr-output-management-unstable-v1-client-protocol.h',
  command: [display_scanner, 'client-header', '@INPUT@', '@OUTPUT@'])
display_protocol = custom_target('display-output-management-code', input: display_xml,
  output: 'wlr-output-management-unstable-v1-protocol.c',
  command: [display_scanner, 'private-code', '@INPUT@', '@OUTPUT@'])
executable('intide-display-helper', 'display-helper.c', display_header, display_protocol,
  dependencies: [dependency('wayland-client'), dependency('json-c')],
  install: true, install_dir: libexecdir)
