wayfire  = dependency('wayfire')
wlroots  = dependency('wlroots-0.20', required: false)
if not wlroots.found()
    wlroots = dependency('wlroots-0.19')
endif
wfconfig = dependency('wf-config')
glm      = dependency('glm', fallback: ['glm', 'glm_dep'])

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

shared_module('wfde',
    ['src/wfde.cpp'],
    cpp_args: plugin_args,
    dependencies: [wayfire, wlroots, wfconfig, glm, dependency('pangocairo')],
    install: true,
    install_dir: plugindir)

output_config_test = executable('test-output-config', '../tests/test_output_config.cpp',
    cpp_args: plugin_args,
    dependencies: [wayfire, wlroots, wfconfig, glm])
test('output-config', output_config_test)

install_data('metadata/wfde.xml', install_dir: metadatadir)
