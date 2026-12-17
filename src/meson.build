# Core library sources
core_sources = files(
  'core/whisper_wrapper.cpp',
  'core/audio_capture.cpp',
  'core/audio_processor.cpp',
  'core/transcription.cpp',
)

# AI module sources
ai_sources = files(
  'ai/openai_client.cpp',
  'ai/prompt_templates.cpp',
  'ai/tts_client.cpp',
)

# Utility sources
utils_sources = files(
  'utils/clipboard.cpp',
  'utils/auto_paste.cpp',
  'utils/config_manager.cpp',
)

# Build core library
libsasayaku_core = static_library('sasayaku_core',
  core_sources,
  dependencies: [whisper_lib, pipewire_dep, spa_dep, threads_dep],
  include_directories: [whisper_include],
  install: false,
)

# Build AI library
libsasayaku_ai = static_library('sasayaku_ai',
  ai_sources,
  dependencies: [curl_dep, json_dep],
  install: false,
)

# Build utils library
libsasayaku_utils = static_library('sasayaku_utils',
  utils_sources,
  dependencies: [gio_dep, json_dep, gtk_dep],
  install: false,
)

# Daemon sources (headless: the GNOME extension provides the UI)
daemon_sources = files(
  'daemon/main.cpp',
  'daemon/dbus_service.cpp',
  'daemon/dbus_helpers.cpp',
  'daemon/computer_use_agent.cpp',
  'daemon/reaction_tree.cpp',
  'daemon/mode_manager.cpp',
  'daemon/window_tracker.cpp',
  'daemon/recording_coordinator.cpp',
)

# Daemon executable. Still links gtk_dep transitively via libsasayaku_utils
# (clipboard uses GdkClipboard); libadwaita is no longer needed.
sasayaku_daemon = executable('sasayaku-daemon',
  daemon_sources,
  link_with: [libsasayaku_core, libsasayaku_ai, libsasayaku_utils],
  dependencies: [gtk_dep, gio_dep, json_dep, threads_dep, whisper_lib],
  include_directories: [whisper_include],
  install: true,
)

# CLI tool
cli_sources = files(
  'cli/main.cpp',
)

sasayaku_cli = executable('sasayaku-cli',
  cli_sources,
  dependencies: [gio_dep],
  install: true,
)

# Unit tests
test_dbus_helpers = executable('test-dbus-helpers',
  ['daemon/dbus_helpers.cpp', 'daemon/dbus_helpers_test.cpp'],
  install: false,
)
test('dbus_helpers', test_dbus_helpers)

test_reaction_tree = executable('test-reaction-tree',
  ['daemon/reaction_tree.cpp', 'daemon/reaction_tree_test.cpp'],
  dependencies: [json_dep],
  cpp_args: ['-UNDEBUG'],
  install: false,
)
test('reaction_tree', test_reaction_tree)

test_translation = executable('test-translation',
  ['daemon/mode_manager.cpp', 'daemon/mode_manager_test.cpp'],
  link_with: [libsasayaku_ai, libsasayaku_utils],
  dependencies: [curl_dep, threads_dep],
  cpp_args: ['-UNDEBUG'],
  install: false,
)
python = find_program('python3')
test('translation_pipeline', python,
  args: [files('../tests/translation_integration.py'), test_translation],
)
gjs = find_program('gjs', required: false)
if gjs.found()
  test('preferences_config', gjs, args: ['-m', files('../tests/daemon_config_test.js')])
endif
dbus_session = find_program('dbus-run-session', required: false)
gdbus = find_program('gdbus', required: false)
if dbus_session.found() and gdbus.found()
  test('daemon_reload', dbus_session,
    args: ['--', python.full_path(), files('../tests/daemon_reload_test.py'), sasayaku_daemon],
  )
  test('computer_use_agent', dbus_session,
    args: ['--', python.full_path(), files('../tests/computer_use_agent_test.py'), sasayaku_daemon],
  )
endif
