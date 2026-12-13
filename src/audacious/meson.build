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
  audacious_sources += ['windows-taskbar.cc']
  if get_option('qt')
    audacious_deps += [qt_dep]
  endif
  audacious_deps += [cxx.find_library('ole32'), cxx.find_library('uuid'), cxx.find_library('comctl32'), cxx.find_library('user32')]
  # Only compile SMTC when the root C++/WinRT compile/link probe succeeds.
  if have_windows_smtc
    audacious_sources += ['windows-smtc.cc']
    audacious_deps += [windowsapp_dep]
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
