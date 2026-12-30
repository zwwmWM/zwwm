project(
  'zwwm',
  ['c', 'cpp'],
  version: files('.version'),
  meson_version: '>=1.4.0',
  default_options: ['cpp_std=c++26', 'cpp_eh=default', 'buildtype=release'],
)

c_compiler = meson.get_compiler('c')
cpp_compiler = meson.get_compiler('cpp')
if c_compiler.get_id() != 'clang' or cpp_compiler.get_id() != 'clang'
  error('zwwm requires Clang for both C and C++')
endif

strict_cpp = ['-Wall', '-Wextra', '-Wpedantic', '-Werror']
runtime_cpp = ['-Wall', '-Wextra', '-Wpedantic']
# Off the release tag, a git checkout is git-rolling-<commit>; without git, .version is used.
zwwm_version = meson.project_version()
git = find_program('git', required: false, native: true)
if git.found()
  source_root = meson.project_source_root()
  git_prefix = run_command(git, '-C', source_root, 'rev-parse', '--show-prefix', check: false)
  # Only zwwm's own checkout counts, not a repository it is vendored into.
  if git_prefix.returncode() == 0 and git_prefix.stdout().strip() == ''
    git_tag = run_command(git, '-C', source_root, 'describe', '--tags', '--exact-match', 'HEAD', check: false)
    if git_tag.returncode() != 0 or git_tag.stdout().strip() != zwwm_version
      git_commit = run_command(git, '-C', source_root, 'rev-parse', '--short', 'HEAD', check: true)
      zwwm_version = 'git-rolling-' + git_commit.stdout().strip()
    endif
    # Copied files are regeneration inputs: meson reconfigures when HEAD moves or a tag is packed.
    git_dir = run_command(git, '-C', source_root, 'rev-parse', '--absolute-git-dir', check: true).stdout().strip()
    git_ref = run_command(git, '-C', source_root, 'symbolic-ref', '-q', 'HEAD', check: false)
    git_watch = ['HEAD', 'packed-refs']
    if git_ref.returncode() == 0
      git_watch += git_ref.stdout().strip()
    endif
    foreach watched : git_watch
      if import('fs').is_file(git_dir / watched)
        configure_file(input: git_dir / watched, output: 'git-' + watched.underscorify(), copy: true)
      endif
    endforeach
  endif
endif
message('zwwm version: ' + zwwm_version)
version_cpp = ['-DZWWM_VERSION="' + zwwm_version + '"']
data_cpp = [
  '-DZWWM_DATA_DIR="' + (get_option('prefix') / get_option('datadir') / 'zwwm') + '"',
  '-DZWWM_SOURCE_DATA_DIR="' + (meson.project_source_root() / 'zwwm' / 'data') + '"',
]
root_inc = include_directories('.')

platform = get_option('platform')
if platform == 'auto'
  platform = host_machine.system() == 'freebsd' ? 'freebsd' : 'linux'
endif
freebsd = platform == 'freebsd'
if freebsd != (host_machine.system() == 'freebsd')
  error('platform=@0@ does not match host system @1@'.format(platform, host_machine.system()))
endif

freebsd_patched = {}
if freebsd
  patch_prog = find_program('patch')
  foreach src : [
    'zwwm-vlk/src/device.cpp',
    'zwwm-vlk/src/image.cpp',
    'zwwm-vlk/src/window.cpp',
    'zwwm/src/runtime_config.cpp',
    'zwwm/src/compositor_server_buffers.cpp',
    'zwwm/src/compositor_server_input.cpp',
    'zwwm/src/compositor_server_xwayland.cpp',
    'zwwm/src/compositor_server_xwayland_selection.cpp',
    'zwwm/src/xwayland_spawn.cpp',
    'zwwm/src/nested_backend.cpp',
    'zwwm/src/runtime_backend.cpp',
    'zwwm/src/portal_capture.cpp',
  ]
    name = src.replace('/src/', '-').replace('/', '-').replace('.cpp', '')
    freebsd_patched += {src: custom_target(
      'freebsd-' + name,
      input: [src, 'packaging/freebsd/platform-patches' / name + '.patch'],
      output: name + '.cpp',
      command: [patch_prog, '-s', '-f', '-o', '@OUTPUT@', '@INPUT0@', '-i', '@INPUT1@'],
    )}
  endforeach
endif

zwayland_scanner = executable(
  'zwayland-scanner',
  ['zwayland-scanner/main.cpp', 'zwayland-scanner/xml.cpp', 'zwayland-scanner/zxml.cpp'],
  cpp_args: strict_cpp,
  native: true,
)

wayland_xml = files('zwwm-protocols/protocols/upstream/wayland/wayland.zxml')
core_server_header = custom_target(
  'wayland-zwayland-server-header',
  input: wayland_xml,
  output: 'wayland-zwayland-server.hpp',
  command: [zwayland_scanner, 'zwayland-server-header', '@INPUT@', '@OUTPUT@'],
)
core_client_header = custom_target(
  'wayland-zwayland-client-header',
  input: wayland_xml,
  output: 'wayland-zwayland-client.hpp',
  command: [zwayland_scanner, 'zwayland-client-header', '@INPUT@', '@OUTPUT@'],
)

wire_inc = include_directories('zwayland/wire/include')
server_inc = include_directories('zwayland/server/include')
client_inc = include_directories('zwayland/client/include')

zwayland_wire = static_library(
  'zwayland-wire',
  ['zwayland/wire/src/message.cpp', 'zwayland/wire/src/connection.cpp'],
  include_directories: wire_inc,
  cpp_args: runtime_cpp,
)
zwayland_wire_dep = declare_dependency(link_with: zwayland_wire, include_directories: wire_inc)

zwayland_server = static_library(
  'zwayland-server',
  ['zwayland/server/src/display.cpp', 'zwayland/server/src/event_loop.cpp', core_server_header],
  include_directories: [root_inc, server_inc, wire_inc],
  dependencies: zwayland_wire_dep,
  cpp_args: runtime_cpp,
)
zwayland_server_dep = declare_dependency(
  link_with: zwayland_server,
  include_directories: [root_inc, server_inc, wire_inc],
  dependencies: zwayland_wire_dep,
  sources: core_server_header,
)

zwayland_client = static_library(
  'zwayland-client',
  ['zwayland/client/src/display.cpp', core_client_header],
  include_directories: [root_inc, client_inc, wire_inc],
  dependencies: zwayland_wire_dep,
  cpp_args: runtime_cpp,
)
zwayland_client_dep = declare_dependency(
  link_with: zwayland_client,
  include_directories: [root_inc, client_inc, wire_inc],
  dependencies: zwayland_wire_dep,
  sources: core_client_header,
)

wayland_protocols_dir = join_paths(
  meson.project_source_root(),
  'zwwm-protocols/protocols/upstream/wayland-protocols',
)
protocol_specs = [
  ['xdg-shell', join_paths(wayland_protocols_dir, 'stable/xdg-shell/xdg-shell.zxml')],
  ['xdg-decoration', join_paths(wayland_protocols_dir, 'unstable/xdg-decoration/xdg-decoration-unstable-v1.zxml')],
  ['xdg-activation', join_paths(wayland_protocols_dir, 'staging/xdg-activation/xdg-activation-v1.zxml')],
  ['xdg-dialog', join_paths(wayland_protocols_dir, 'staging/xdg-dialog/xdg-dialog-v1.zxml')],
  ['viewporter', join_paths(wayland_protocols_dir, 'stable/viewporter/viewporter.zxml')],
  ['presentation-time', join_paths(wayland_protocols_dir, 'stable/presentation-time/presentation-time.zxml')],
  ['linux-dmabuf', join_paths(wayland_protocols_dir, 'stable/linux-dmabuf/linux-dmabuf-v1.zxml')],
  ['fractional-scale', join_paths(wayland_protocols_dir, 'staging/fractional-scale/fractional-scale-v1.zxml')],
  ['cursor-shape', join_paths(wayland_protocols_dir, 'staging/cursor-shape/cursor-shape-v1.zxml')],
  ['tearing-control', join_paths(wayland_protocols_dir, 'staging/tearing-control/tearing-control-v1.zxml')],
  ['explicit-sync', join_paths(wayland_protocols_dir, 'unstable/linux-explicit-synchronization/linux-explicit-synchronization-unstable-v1.zxml')],
  ['linux-drm-syncobj', join_paths(wayland_protocols_dir, 'staging/linux-drm-syncobj/linux-drm-syncobj-v1.zxml')],
  ['relative-pointer', join_paths(wayland_protocols_dir, 'unstable/relative-pointer/relative-pointer-unstable-v1.zxml')],
  ['pointer-constraints', join_paths(wayland_protocols_dir, 'unstable/pointer-constraints/pointer-constraints-unstable-v1.zxml')],
  ['pointer-gestures', join_paths(wayland_protocols_dir, 'unstable/pointer-gestures/pointer-gestures-unstable-v1.zxml')],
  ['tablet', join_paths(wayland_protocols_dir, 'unstable/tablet/tablet-unstable-v2.zxml')],
  ['text-input-v3', join_paths(wayland_protocols_dir, 'unstable/text-input/text-input-unstable-v3.zxml')],
  ['primary-selection', join_paths(wayland_protocols_dir, 'unstable/primary-selection/primary-selection-unstable-v1.zxml')],
  ['ext-idle-notify', join_paths(wayland_protocols_dir, 'staging/ext-idle-notify/ext-idle-notify-v1.zxml')],
  ['xdg-output', join_paths(wayland_protocols_dir, 'unstable/xdg-output/xdg-output-unstable-v1.zxml')],
  ['idle-inhibit', join_paths(wayland_protocols_dir, 'unstable/idle-inhibit/idle-inhibit-unstable-v1.zxml')],
  ['keyboard-shortcuts-inhibit', join_paths(wayland_protocols_dir, 'unstable/keyboard-shortcuts-inhibit/keyboard-shortcuts-inhibit-unstable-v1.zxml')],
  ['drm-lease', join_paths(wayland_protocols_dir, 'staging/drm-lease/drm-lease-v1.zxml')],
  ['session-lock', join_paths(wayland_protocols_dir, 'staging/ext-session-lock/ext-session-lock-v1.zxml')],
  ['zwwm-tags-unstable-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/zwwm-tags-unstable-v1.zxml')],
  ['zwwm-data-control-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/zwwm-data-control-v1.zxml')],
  ['wlr-data-control-unstable-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/wlr-data-control-unstable-v1.zxml')],
  ['zwwm-layer-shell-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/zwwm-layer-shell-v1.zxml')],
  ['zwwm-focus-grab-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/zwwm-focus-grab-v1.zxml')],
  ['zwwm-decoration-manager-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/zwwm-decoration-manager-v1.zxml')],
  ['zwwm-virtual-keyboard-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/zwwm-virtual-keyboard-v1.zxml')],
  ['zwwm-window-manager-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/zwwm-window-manager-v1.zxml')],
  ['zwwm-layout-manager-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/zwwm-layout-manager-v1.zxml')],
  ['xwlr-layer-shell-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/xwlr-layer-shell-v1.zxml')],
  ['zwwm-screencopy-view-unstable-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/zwwm-screencopy-view-unstable-v1.zxml')],
  ['ext-zwwm-toplevels-unstable-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/ext-zwwm-toplevels-unstable-v1.zxml')],
  ['ext-zwwm-manager-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/ext-zwwm-manager-v1.zxml')],
  ['zwwm-client-connection-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/zwwm-client-connection-v1.zxml')],
  ['xwayland-shell', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/zwwm-xwayland-shell-v1.zxml')],
  ['wlr-output-power-management-unstable-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/wlr-output-power-management-unstable-v1.zxml')],
  ['input-method-unstable-v2', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/input-method-unstable-v2.zxml')],
  ['virtual-keyboard-unstable-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/virtual-keyboard-unstable-v1.zxml')],
  ['zwwm-edge-swipe-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/zwwm-edge-swipe-v1.zxml')],
  ['zwwm-capture-access-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/zwwm-capture-access-v1.zxml')],
  ['zwwm-hdr-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/zwwm-hdr-v1.zxml')],
  ['zwwm-tearing-control-v1', join_paths(meson.project_source_root(), 'zwwm-protocols/protocols/zwwm-tearing-control-v1.zxml')],
]

protocol_server_headers = []
protocol_client_headers = []
foreach spec : protocol_specs
  protocol_input = files(spec[1])
  protocol_server_headers += custom_target(
    spec[0] + '-zwayland-server-header',
    input: protocol_input,
    output: spec[0] + '-zwayland-server.hpp',
    command: [zwayland_scanner, 'zwayland-server-header', '@INPUT@', '@OUTPUT@'],
  )
  protocol_client_headers += custom_target(
    spec[0] + '-zwayland-client-header',
    input: protocol_input,
    output: spec[0] + '-zwayland-client.hpp',
    command: [zwayland_scanner, 'zwayland-client-header', '@INPUT@', '@OUTPUT@'],
  )
endforeach
protocol_server_dep = declare_dependency(include_directories: root_inc, sources: protocol_server_headers)
protocol_client_dep = declare_dependency(include_directories: root_inc, sources: protocol_client_headers)

zw_lang_inc = include_directories('zw-lang/include')
zw_lang = static_library(
  'zw_lang',
  'zw-lang/src/config.cpp',
  include_directories: zw_lang_inc,
  cpp_args: strict_cpp,
)
zw_lang_dep = declare_dependency(link_with: zw_lang, include_directories: zw_lang_inc)

vulkan = dependency('vulkan', version: '>=1.3')
libdrm = dependency('libdrm')
libpng = dependency('libpng')
glslang = dependency(
  'glslang',
  method: 'cmake',
  modules: ['glslang::glslang', 'glslang::SPIRV', 'glslang::glslang-default-resource-limits'],
  required: false,
)
if not glslang.found()
  glslang = declare_dependency(dependencies: [
    cpp_compiler.find_library('glslang'),
    cpp_compiler.find_library('SPIRV'),
    cpp_compiler.find_library('glslang-default-resource-limits'),
  ])
endif
# Vulkan create-info structs are filled with partial designated initializers.
vulkan_cpp = strict_cpp + ['-Wno-missing-designated-field-initializers']

zwwm_vlk_inc = include_directories('zwwm-vlk/include')
zwwm_vlk_sources = []
foreach src : ['zwwm-vlk/src/device.cpp', 'zwwm-vlk/src/dmabuf.cpp', 'zwwm-vlk/src/image.cpp', 'zwwm-vlk/src/window.cpp']
  zwwm_vlk_sources += freebsd_patched.get(src, src)
endforeach
zwwm_vlk = static_library(
  'zwwm-vlk',
  zwwm_vlk_sources,
  include_directories: [zwwm_vlk_inc] + (freebsd ? [include_directories('zwwm-vlk/src')] : []),
  dependencies: [zwayland_client_dep, vulkan, libdrm],
  cpp_args: vulkan_cpp,
)
zwwm_vlk_dep = declare_dependency(
  link_with: zwwm_vlk,
  include_directories: zwwm_vlk_inc,
  dependencies: [zwayland_client_dep, vulkan],
)

renderer_inc = include_directories('zwwm-renderer/include')
zwwm_renderer = static_library(
  'zwwm_renderer',
  [
    'zwwm-renderer/src/color.cpp',
    'zwwm-renderer/src/aces.cpp',
    'zwwm-renderer/src/scene.cpp',
    'zwwm-renderer/src/shader_compiler.cpp',
    'zwwm-renderer/src/vulkan.cpp',
  ],
  include_directories: [renderer_inc, root_inc],
  dependencies: [zwwm_vlk_dep, libpng, glslang],
  cpp_args: vulkan_cpp + data_cpp,
)
zwwm_renderer_dep = declare_dependency(
  link_with: zwwm_renderer,
  include_directories: [renderer_inc, root_inc],
  dependencies: [zwwm_vlk_dep, libpng, glslang],
)

zwwm_inc = include_directories('zwwm/include')
zwwm_src_inc = freebsd ? [include_directories('zwwm/src')] : []
inotify = []
if freebsd and not cpp_compiler.has_function('inotify_init1', prefix: '#include <sys/inotify.h>')
  inotify = dependency('libinotify')
endif
xkbcommon = dependency('xkbcommon')
zwwm_master_stack = static_library(
  'zwwm_master_stack',
  'zwwm/src/layout/master_stack.cpp',
  include_directories: zwwm_inc,
  dependencies: zwwm_renderer_dep,
  cpp_args: strict_cpp,
)
zwwm_master_stack_dep = declare_dependency(
  link_with: zwwm_master_stack,
  include_directories: zwwm_inc,
  dependencies: zwwm_renderer_dep,
)

zwwm_animation = static_library(
  'zwwm_animation',
  'zwwm/src/animation.cpp',
  include_directories: zwwm_inc,
  dependencies: zwwm_renderer_dep,
  cpp_args: strict_cpp,
)
zwwm_animation_dep = declare_dependency(
  link_with: zwwm_animation,
  include_directories: zwwm_inc,
  dependencies: zwwm_renderer_dep,
)

zwwm_runtime_config = static_library(
  'zwwm_runtime_config',
  freebsd_patched.get('zwwm/src/runtime_config.cpp', 'zwwm/src/runtime_config.cpp'),
  'zwwm/src/config_validation.cpp',
  include_directories: [zwwm_inc] + zwwm_src_inc,
  dependencies: [zwayland_server_dep, xkbcommon, zw_lang_dep, zwwm_master_stack_dep, zwwm_animation_dep, inotify],
  cpp_args: strict_cpp + data_cpp,
)
zwwm_runtime_config_dep = declare_dependency(
  link_with: zwwm_runtime_config,
  include_directories: zwwm_inc,
  dependencies: [zwayland_server_dep, xkbcommon, zw_lang_dep, zwwm_master_stack_dep, zwwm_animation_dep],
)

zwwm_canvas = static_library(
  'zwwm_canvas',
  'zwwm/src/layout/canvas.cpp',
  include_directories: zwwm_inc,
  cpp_args: strict_cpp,
)
zwwm_canvas_dep = declare_dependency(
  link_with: zwwm_canvas,
  include_directories: zwwm_inc,
)

zwwm_focus_fibonacci = static_library(
  'zwwm_focus_fibonacci',
  'zwwm/src/layout/focus_fibonacci.cpp',
  include_directories: zwwm_inc,
  dependencies: zwwm_master_stack_dep,
  cpp_args: strict_cpp,
)
zwwm_focus_fibonacci_dep = declare_dependency(
  link_with: zwwm_focus_fibonacci,
  include_directories: zwwm_inc,
  dependencies: zwwm_master_stack_dep,
)

zwwm_camera = static_library(
  'zwwm_camera',
  'zwwm/src/camera.cpp',
  include_directories: zwwm_inc,
  cpp_args: strict_cpp,
)
zwwm_camera_dep = declare_dependency(
  link_with: zwwm_camera,
  include_directories: zwwm_inc,
)

compositor_sources = [
  'zwwm/src/compositor_server.cpp',
  'zwwm/src/compositor_server_buffers.cpp',
  'zwwm/src/compositor_server_data_device.cpp',
  'zwwm/src/compositor_server_input.cpp',
  'zwwm/src/compositor_server_virtual_keyboard.cpp',
  'zwwm/src/compositor_server_text_input.cpp',
  'zwwm/src/compositor_server_edge_swipe.cpp',
  'zwwm/src/compositor_server_output_power.cpp',
  'zwwm/src/compositor_server_touch.cpp',
  'zwwm/src/compositor_server_idle.cpp',
  'zwwm/src/compositor_server_tearing.cpp',
  'zwwm/src/compositor_server_layer_shell.cpp',
  'zwwm/src/compositor_server_focus_grab.cpp',
  'zwwm/src/compositor_server_decoration.cpp',
  'zwwm/src/compositor_server_session_lock.cpp',
  'zwwm/src/compositor_server_surface_extensions.cpp',
  'zwwm/src/compositor_server_hdr.cpp',
  'zwwm/src/compositor_server_syncobj.cpp',
]
compositor_deps = [
  zwayland_server_dep,
  protocol_server_dep,
  xkbcommon,
  zwwm_runtime_config_dep,
  zwwm_master_stack_dep,
  zwwm_canvas_dep,
  zwwm_focus_fibonacci_dep,
  zwwm_camera_dep,
  zwwm_renderer_dep,
]
compositor_args = strict_cpp
if get_option('xwayland')
  compositor_sources += [
    'zwwm/src/compositor_server_xwayland.cpp',
    'zwwm/src/compositor_server_xwayland_dnd.cpp',
    'zwwm/src/compositor_server_xwayland_selection.cpp',
    'zwwm/src/xwayland_spawn.cpp',
  ]
  compositor_deps += [dependency('xcb'), dependency('xcb-composite'), dependency('xcb-xfixes')]
  compositor_args += ['-DZWWM_XWAYLAND=1']
endif
compositor_build_sources = []
foreach src : compositor_sources
  compositor_build_sources += freebsd_patched.get(src, src)
endforeach
zwwm_compositor = static_library(
  'zwwm_compositor',
  compositor_build_sources,
  include_directories: [zwwm_inc, root_inc] + zwwm_src_inc,
  dependencies: compositor_deps,
  cpp_args: compositor_args,
)
zwwm_compositor_dep = declare_dependency(
  link_with: zwwm_compositor,
  include_directories: [zwwm_inc, root_inc],
  dependencies: compositor_deps,
)

pipewire = dependency('libpipewire-0.3', include_type: 'system')
spa = dependency('libspa-0.2', include_type: 'system')
# The portal, zwwm-notify and zwwm-screenshot draw their UI with vw (github:binarylinuxx/vw).
vw_dep = dependency('vw', method: 'cmake', modules: ['vw::vw'], required: get_option('vw'))
if vw_dep.found()
  # sd-bus: libsystemd, or basu where there is no systemd.
  sdbus_dep = dependency('libsystemd', required: false)
  sdbus_args = []
  if not sdbus_dep.found()
    sdbus_dep = dependency('basu')
    sdbus_args = ['-DZWWM_SD_BUS_BASU']
  endif
  # vw props are aggregates whose defaulted fields are left out on purpose.
  vw_cpp = strict_cpp + ['-Wno-missing-designated-field-initializers']
  zwwm_ui_inc = include_directories('zwwm-ui/include')
  # Selection overlay shader in vw's .vws format. A staged vw's compiler and header are found
  # through cmake_prefix_path, an installed one's on PATH.
  vw_shaderc_dirs = []
  vw_shaderc_args = []
  foreach root : get_option('cmake_prefix_path')
    vw_shaderc_dirs += root / 'bin'
    vw_shaderc_args += ['-I', root / 'include']
  endforeach
  vw_shaderc = find_program('vw-shaderc', dirs: vw_shaderc_dirs)
  zwwm_ui_shader_dir = get_option('prefix') / get_option('datadir') / 'zwwm-ui'
  custom_target(
    'zwwm-ui-selection-shader',
    input: 'zwwm-ui/shaders/selection.comp',
    output: 'selection.vws',
    command: [vw_shaderc, vw_shaderc_args, '@INPUT@', '-o', '@OUTPUT@'],
    build_by_default: true,
    install: true,
    install_dir: get_option('datadir') / 'zwwm-ui',
  )
  zwwm_ui = static_library(
    'zwwm-ui',
    [
      'zwwm-ui/src/controls.cpp',
      'zwwm-ui/src/file_browser.cpp',
      'zwwm-ui/src/file_scan.cpp',
      'zwwm-ui/src/file_types.cpp',
      'zwwm-ui/src/fuzzy.cpp',
      'zwwm-ui/src/pixels.cpp',
      'zwwm-ui/src/png.cpp',
      'zwwm-ui/src/selection.cpp',
      'zwwm-ui/src/theme.cpp',
    ],
    include_directories: [zwwm_ui_inc],
    dependencies: [vw_dep, inotify, dependency('threads')],
    cpp_args: vw_cpp + ['-DZWWM_UI_SHADER_DIRS="' + zwwm_ui_shader_dir + ':' + meson.current_build_dir() + '"'],
  )
  zwwm_ui_dep = declare_dependency(link_with: zwwm_ui, include_directories: zwwm_ui_inc,
                                   dependencies: [vw_dep, inotify, dependency('threads')])

  portal_helper = executable(
    'xdg-desktop-portal-zwwm',
    [
      'xdg-desktop-portal-zwwm/src/main.cpp',
      'xdg-desktop-portal-zwwm/src/access_portal.cpp',
      'xdg-desktop-portal-zwwm/src/bus.cpp',
      'xdg-desktop-portal-zwwm/src/capture_client.cpp',
      'xdg-desktop-portal-zwwm/src/captures.cpp',
      'xdg-desktop-portal-zwwm/src/dialogs.cpp',
      'xdg-desktop-portal-zwwm/src/file_chooser_portal.cpp',
      'xdg-desktop-portal-zwwm/src/loop.cpp',
      'xdg-desktop-portal-zwwm/src/screenshot_portal.cpp',
      'xdg-desktop-portal-zwwm/src/screencast_portal.cpp',
      'xdg-desktop-portal-zwwm/src/settings_portal.cpp',
      'xdg-desktop-portal-zwwm/src/pipewire_stream.cpp',
    ],
    include_directories: [root_inc],
    dependencies: [pipewire, spa, libdrm, dependency('gbm'), sdbus_dep, zwayland_client_dep, protocol_client_dep,
                   zwwm_ui_dep],
    cpp_args: vw_cpp + sdbus_args,
    install: true,
  )

  executable(
    'zwwm-notify',
    'zwwm-notify/main.cpp',
    dependencies: [zwwm_ui_dep],
    cpp_args: vw_cpp,
    install: true,
  )

  executable(
    'zwwm-screenshot',
    ['zwwm-screenshot/src/clipboard.cpp', 'zwwm-screenshot/src/main.cpp'],
    include_directories: [root_inc],
    dependencies: [zwayland_client_dep, protocol_client_dep, zwwm_ui_dep],
    cpp_args: vw_cpp,
    install: true,
  )
endif

if freebsd and not cpp_compiler.has_header('linux/input-event-codes.h', dependencies: dependency('libinput'))
  error('linux/input-event-codes.h not found; install devel/evdev-proto')
endif

zwwm = executable(
  'zwwm',
  [
    'zwwm/src/main.cpp',
    'zwwm/src/plugin_loader.cpp',
    'zwwm/src/config_notifier.cpp',
    'zwwm/src/manager_protocol.cpp',
    'zwwm/src/client_connection_protocol.cpp',
    'zwwm/src/window_manager_protocol.cpp',
    'zwwm/src/layout_manager_protocol.cpp',
    freebsd_patched.get('zwwm/src/nested_backend.cpp', 'zwwm/src/nested_backend.cpp'),
    'zwwm/src/nested_backend_touch.cpp',
    freebsd_patched.get('zwwm/src/runtime_backend.cpp', 'zwwm/src/runtime_backend.cpp'),
    freebsd_patched.get('zwwm/src/portal_capture.cpp', 'zwwm/src/portal_capture.cpp'),
  ],
  include_directories: [zwwm_inc, root_inc] + zwwm_src_inc,
  dependencies: [
    zwayland_server_dep,
    zwayland_client_dep,
    protocol_server_dep,
    protocol_client_dep,
    dependency('libdrm'),
    dependency('libudev'),
    dependency('libseat'),
    dependency('libinput'),
    dependency('gbm'),
    xkbcommon,
    dependency('xcursor'),
    cpp_compiler.find_library('dl'),
    zwwm_compositor_dep,
    zw_lang_dep,
    zwwm_runtime_config_dep,
    zwwm_master_stack_dep,
    zwwm_renderer_dep,
    zwwm_animation_dep,
  ],
  cpp_args: strict_cpp + version_cpp + ['-DZWWM_PORTAL_EXECUTABLE="xdg-desktop-portal-zwwm"'],
  install: true,
)

shared_module(
  'zwwm-demo-plugin',
  'zwwm/src/demo_plugin.cpp',
  name_prefix: '',
  include_directories: zwwm_inc,
  cpp_args: strict_cpp,
  install: true,
  install_dir: get_option('libdir') / 'zwwm/plugins',
)

zwwmctl = executable(
  'zwwmctl',
  'zwwmctl/main.cpp',
  include_directories: root_inc,
  dependencies: [zwayland_client_dep, protocol_client_dep],
  cpp_args: strict_cpp + version_cpp,
  install: true,
)

executable(
  'zwwm-session',
  'zwwm-session/main.cpp',
  cpp_args: strict_cpp,
  install: true,
)

install_data(
  'zwwm/tools/zwwm-migrate-config',
  install_dir: get_option('bindir'),
  install_mode: 'rwxr-xr-x',
)

install_data(
  ['xdg-desktop-portal-zwwm/data/zwwm.portal', 'xdg-desktop-portal-zwwm/data/zwwm-gtk.portal'],
  install_dir: join_paths(get_option('datadir'), 'xdg-desktop-portal/portals'),
)
install_data(
  'xdg-desktop-portal-zwwm/data/zwwm-portals.conf',
  install_dir: join_paths(get_option('datadir'), 'xdg-desktop-portal'),
)
install_data(
  'xdg-desktop-portal-zwwm/data/org.freedesktop.impl.portal.desktop.zwwm.service',
  install_dir: join_paths(get_option('datadir'), 'dbus-1/services'),
)
install_data('zwwm/data/config.zw', install_dir: '/etc/xdg/zwwm')
install_data('zwwm/data/background.png', install_dir: '/etc/xdg/zwwm/background')
install_data('zwwm/data/config.zw', install_dir: get_option('datadir') / 'zwwm')
install_data('zwwm/data/background.png', install_dir: get_option('datadir') / 'zwwm/background')
install_data(
  'zwwm/data/shaders/window.frag',
  'zwwm/data/shaders/kawase-glass.frag',
  'zwwm/data/shaders/border.frag',
  'zwwm/data/shaders/background.frag',
  'zwwm/data/shaders/shadow.frag',
  'zwwm-renderer/shaders/zwwm.glsl',
  install_dir: '/etc/xdg/zwwm/shaders',
)
install_data(
  'zwwm/data/shaders/window.frag',
  'zwwm/data/shaders/kawase-glass.frag',
  'zwwm/data/shaders/border.frag',
  'zwwm/data/shaders/background.frag',
  'zwwm/data/shaders/shadow.frag',
  'zwwm-renderer/shaders/zwwm.glsl',
  install_dir: get_option('datadir') / 'zwwm/shaders',
)
install_data('zwwm/data/zwwm.desktop', install_dir: get_option('datadir') / 'wayland-sessions')
install_headers('zwwm/include/zwwm/plugin.hpp', subdir: 'zwwm')
foreach installed_protocol : ['zwwm-layer-shell-v1', 'zwwm-client-connection-v1', 'xwlr-layer-shell-v1',
                              'zwwm-decoration-manager-v1', 'zwwm-virtual-keyboard-v1', 'zwwm-window-manager-v1',
                              'zwwm-layout-manager-v1', 'zwwm-hdr-v1', 'zwwm-tearing-control-v1']
  custom_target(
    installed_protocol + '-xml',
    input: 'zwwm-protocols/protocols/' + installed_protocol + '.zxml',
    output: installed_protocol + '.xml',
    command: [zwayland_scanner, 'xml', '@INPUT@', '@OUTPUT@'],
    install: true,
    install_dir: get_option('datadir') / 'zwwm/protocols',
  )
endforeach
install_data(
  'LICENSE',
  install_dir: get_option('datadir') / 'doc/zwwm',
)
