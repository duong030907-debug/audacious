audacious_deps = [glib_dep, thread_dep]
audacious_libs = [libaudcore_lib]
audacious_incs = [src_inc]
audacious_kwargs = {}

audacious_sources = [
  'main.cc',
  'signals.cc',
  'util.cc'
]


if get_option('dbus')
  audacious_sources += ['dbus-server.cc']
  audacious_libs += [aud_dbus_lib]
  audacious_deps += [aud_dbus_deps]
  audacious_incs += [aud_dbus_inc]
endif


if have_windows
  # C++/WinRT is isolated to native MSVC builds.  MinGW Windows builds retain
  # their existing toolchain and simply omit this optional integration.
  if cxx.get_id() == 'msvc'
    conf.set10('HAVE_WINDOWS_SMTC', true)
    audacious_sources += ['windows-smtc.cc']
    audacious_deps += [cxx.find_library('windowsapp', required: true)]
  endif

  windows = import('windows')
  audacious_sources += windows.compile_resources('audacious.rc',
    include_directories: [meson.current_build_dir()]
  )

  if meson.version().version_compare('>= 0.56')
    audacious_kwargs += {'win_subsystem': 'windows'}
  endif
endif


audacious_exe = executable('audacious',
  audacious_sources,
  include_directories: audacious_incs,
  dependencies: audacious_deps,
  link_with: audacious_libs,
  kwargs: audacious_kwargs,
  install: true
)
