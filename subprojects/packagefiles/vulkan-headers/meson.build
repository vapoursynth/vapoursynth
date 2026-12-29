project('vulkan-headers',
    license: 'Apache-2.0 OR MIT',
    version: '1.4.370',
)

# not is_system, see where VapourSynth's meson.build looks for the headers
vulkan_headers_dep = declare_dependency(
    include_directories: include_directories('include'),
)

meson.override_dependency('vulkan-headers', vulkan_headers_dep)
