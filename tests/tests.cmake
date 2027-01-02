# ── AetherSDR test registration ──────────────────────────────────────────────
#
# Every test target in the project is declared here. Split out of the root
# CMakeLists.txt, which this cut roughly in half.
#
# Two things in here are NOT tests: ax25_replay and ax25_session_analyze are
# EXCLUDE_FROM_ALL analysis tools. They moved with their neighbourhood rather
# than being singled out — they sit in AETHER_SETTINGS_CONSUMERS alongside the
# test targets, and separating them would have made the move non-verbatim for
# no gain. If a third such tool appears, that is the point to reconsider
# whether they want a file of their own.
#
# Pulled in by `include(tests/tests.cmake)` from the root file, NOT by
# add_subdirectory(). That is deliberate and load-bearing:
#
#   include() executes in the CALLER's directory scope, so CMAKE_CURRENT_SOURCE_DIR
#   is still the repository root here. Every relative path below — tests/foo.cpp,
#   src/gui/Bar.cpp, target_include_directories(... PRIVATE src) — resolves exactly
#   as it did when these lines lived in the root file, and the ten
#   ${CMAKE_CURRENT_SOURCE_DIR} references in this file (tools/*.py,
#   docs/automation/*.csv, AETHER_SOURCE_DIR) still point at the repo root.
#
#   Under add_subdirectory(tests) all of those would silently re-root to
#   <repo>/tests. The ~800 source paths would fail loudly, which is survivable;
#   the ${CMAKE_CURRENT_SOURCE_DIR} ones would fail QUIETLY — an env var handed to
#   a passing test pointing one directory too deep. That is the failure mode this
#   choice avoids, and the reason not to "tidy" it into add_subdirectory() later.
#
# So: write paths here relative to the REPOSITORY ROOT, exactly as you would have
# in the root CMakeLists.txt — `tests/my_new_test.cpp`, not `my_new_test.cpp`.
#
# Adding a test: drop <feature>_test.cpp into tests/ and declare it here. There is
# no glob; every test is declared explicitly. Copy a neighbouring target's block.
# See tests/README.md.

# ── Guard: no test registration in the root CMakeLists.txt ───────────────────
# Fails the configure step if a test target is declared in the root file, so that
# anyone reaching for the old location finds out immediately — with a message that
# names the right one — rather than at review time, or not at all.
#
# This scans the root listfile as text rather than overriding add_test(). An
# override cannot work here: include() keeps this file in the root's directory
# scope, so a command override could not tell the two files apart. Scanning from
# THIS file (rather than from the root file scanning itself) is also what keeps
# the patterns below from matching their own source text.
# CMAKE_CURRENT_LIST_DIR, not CMAKE_SOURCE_DIR: this resolves relative to THIS
# file, so it keeps pointing at the right listfile if the project is ever
# consumed from a superproject, where CMAKE_SOURCE_DIR is the parent's.
file(READ "${CMAKE_CURRENT_LIST_DIR}/../CMakeLists.txt" _aether_root_listfile)
string(REGEX REPLACE "#[^\n]*" "" _aether_root_code "${_aether_root_listfile}")
string(REGEX MATCHALL "add_executable[ \t]*\\([A-Za-z0-9_-]+_test"
       _aether_stray_targets "${_aether_root_code}")
string(REGEX MATCHALL "add_test[ \t]*\\(" _aether_stray_registrations "${_aether_root_code}")
if(_aether_stray_targets OR _aether_stray_registrations)
    set(_aether_strays ${_aether_stray_targets} ${_aether_stray_registrations})
    list(JOIN _aether_strays ", " _aether_stray_list)
    message(FATAL_ERROR
        "Test registration found in the root CMakeLists.txt: ${_aether_stray_list}\n"
        "Every test target is declared in tests/tests.cmake. Move the block there "
        "verbatim — paths in that file are still relative to the repository root, "
        "so nothing needs rewriting. See tests/README.md.")
endif()
unset(_aether_root_listfile)
unset(_aether_root_code)
unset(_aether_stray_targets)
unset(_aether_stray_registrations)

# Socket-free QWidget update coalescing, trailing delivery and lifetime.
add_executable(window_repaint_scheduler_test
    tests/window_repaint_scheduler_test.cpp
    src/gui/WindowRepaintScheduler.cpp)
target_include_directories(window_repaint_scheduler_test PRIVATE src)
target_link_libraries(window_repaint_scheduler_test PRIVATE Qt6::Widgets Qt6::Test)
add_test(NAME window_repaint_scheduler_test COMMAND window_repaint_scheduler_test)
set_tests_properties(window_repaint_scheduler_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# ── Shared objects for tests that do not link aethercore (#6214) ─────────────
# The light tests compile a few app sources themselves rather than linking the
# engine. Each is compiled ONCE here and handed to those tests as
# $<TARGET_OBJECTS:...>, instead of once per test that lists it (75 tests
# compile the settings store, 63 LogManager, 65 AsyncLogWriter).
# OBJECT, not STATIC, for the same reason as aether_test_wisdom_isolation:
# every object is linked, as when the test listed the source, so nothing that
# matters only through a static initializer can be dropped.
#
# Use these only in a test that does not link aethercore or
# aetherdesktop_support. Those already contain the same code, and a second
# copy of AppSettings next to libaethercore.so (AETHER_SHARED_CORE) would be a
# second singleton. A test that touches AppSettings adds
# $<TARGET_OBJECTS:aether_test_settings> and still joins
# AETHER_SETTINGS_CONSUMERS for aether_sqlite3. LogManager calls AppSettings,
# so aether_test_log_manager needs aether_test_settings too. The settings
# sanitizer scrubs its dump with redactPii(), so aether_test_settings needs
# aether_test_async_log_writer.
add_library(aether_test_settings OBJECT ${AETHER_SETTINGS_SOURCES})
target_include_directories(aether_test_settings PRIVATE src)
target_link_libraries(aether_test_settings PRIVATE Qt6::Core aether_sqlite3)

add_library(aether_test_log_manager OBJECT src/core/LogManager.cpp)
target_include_directories(aether_test_log_manager PRIVATE src)
target_link_libraries(aether_test_log_manager PRIVATE Qt6::Core)

add_library(aether_test_async_log_writer OBJECT src/core/AsyncLogWriter.cpp)
target_include_directories(aether_test_async_log_writer PRIVATE src)
target_link_libraries(aether_test_async_log_writer PRIVATE Qt6::Core)

# Shared GUI and theme objects: one per source, so a test links exactly what it
# names, and any test may take them, even one linking aethercore. Only sources
# whose includes read no feature define (HAVE_*, AETHER_*) belong here, since
# they build without the test's defines; a source like ControlAvailabilityRegistry.cpp,
# which reads HAVE_DBUS/HAVE_PIPEWIRE, uses "Shared app-source objects" below.
function(aether_add_test_gui_object name source)
    add_library(${name} OBJECT ${source})
    target_include_directories(${name} PRIVATE src)
    target_link_libraries(${name} PRIVATE Qt6::Widgets)
    set_target_properties(${name} PROPERTIES AUTOMOC ON)
endfunction()
aether_add_test_gui_object(aether_test_drag_value_popup src/gui/DragValuePopup.cpp)
aether_add_test_gui_object(aether_test_frameless_resizer src/gui/FramelessResizer.cpp)
aether_add_test_gui_object(aether_test_frameless_title_bar src/gui/FramelessWindowTitleBar.cpp)
aether_add_test_gui_object(aether_test_canon_window src/gui/CanonWindow.cpp)
aether_add_test_gui_object(aether_test_canon_message_box src/gui/CanonMessageBox.cpp)
aether_add_test_gui_object(aether_test_modem_chrome src/gui/ModemChrome.cpp)
aether_add_test_gui_object(aether_test_persistent_dialog src/gui/PersistentDialog.cpp)
# Its glass ground paints with CanonWindow's, so a test also takes aether_test_canon_window.
target_sources(aether_test_persistent_dialog PRIVATE src/gui/GlassGround.cpp)
aether_add_test_gui_object(aether_test_slice_color_manager src/gui/SliceColorManager.cpp)
aether_add_test_gui_object(aether_test_slice_label src/gui/SliceLabel.cpp)
aether_add_test_gui_object(aether_test_theme_manager src/core/ThemeManager.cpp)
# ThemeManager.cpp calls seedGeneratedDefaults(), which lives only here: a test
# that takes aether_test_theme_manager takes this too, or fails to link.
aether_add_test_gui_object(aether_test_theme_seed src/core/ThemeSeedGenerated.cpp)
# ── Shared app-source objects ────────────────────────────────────────────────
# App sources many tests used to compile again each (#6214): compiled once here,
# taken as $<TARGET_OBJECTS:...>. The desktop variant takes aethercore's and
# aetherdesktop_support's usage requirements, so its feature defines (HAVE_*,
# AETHER_*) are the ones a test linking aethercore compiles it with; use it only
# in such a test. A test that compiles one of these with different defines, or with
# tests/fakes shadowing a header, keeps its own copy.
function(aether_add_test_desktop_object name source)
    add_library(${name} OBJECT ${source})
    target_include_directories(${name} PRIVATE src)
    target_link_libraries(${name} PRIVATE aethercore aetherdesktop_support Qt6::Widgets)
    set_target_properties(${name} PROPERTIES AUTOMOC ON)
endfunction()
aether_add_test_desktop_object(aether_test_radio_setup_dialog src/gui/RadioSetupDialog.cpp)
aether_add_test_desktop_object(aether_test_radio_setup_dialog_peripherals src/gui/RadioSetupDialog_Peripherals.cpp)
aether_add_test_desktop_object(aether_test_passive_amp_settings_widget src/gui/PassiveAmpSettingsWidget.cpp)
aether_add_test_desktop_object(aether_test_antenna_genius_setup_dialog src/gui/AntennaGeniusSetupDialog.cpp)
aether_add_test_desktop_object(aether_test_tuner_genius_setup_dialog src/gui/TunerGeniusSetupDialog.cpp)
aether_add_test_desktop_object(aether_test_power_genius_setup_dialog src/gui/PowerGeniusSetupDialog.cpp)
aether_add_test_desktop_object(aether_test_control_availability_registry src/gui/ControlAvailabilityRegistry.cpp)
aether_add_test_desktop_object(aether_test_vfo_widget src/gui/VfoWidget.cpp)
target_sources(aether_test_vfo_widget PRIVATE src/gui/VfoFlagGlass.cpp)
aether_add_test_desktop_object(aether_test_dsp_advanced_controls src/gui/DspAdvancedControls.cpp)
aether_add_test_desktop_object(aether_test_rx_applet src/gui/RxApplet.cpp)
aether_add_test_desktop_object(aether_test_ntp_sources_page src/gui/NtpSourcesPage.cpp)
aether_add_test_desktop_object(aether_test_rtl_receiver_settings_widget src/gui/RtlReceiverSettingsWidget.cpp)
aether_add_test_desktop_object(aether_test_spectrum_overlay_menu src/gui/SpectrumOverlayMenu.cpp)
aether_add_test_desktop_object(aether_test_kat500_advanced_widget src/gui/Kat500AdvancedWidget.cpp)
aether_add_test_desktop_object(aether_test_kxpa100_advanced_widget src/gui/Kxpa100AdvancedWidget.cpp)
aether_add_test_desktop_object(aether_test_kpa500_advanced_widget src/gui/Kpa500AdvancedWidget.cpp)
aether_add_test_desktop_object(aether_test_connection_panel src/gui/ConnectionPanel.cpp)
aether_add_test_desktop_object(aether_test_phone_cw_applet src/gui/PhoneCwApplet.cpp)
aether_add_test_desktop_object(aether_test_kiwi_public_receiver_picker src/gui/KiwiPublicReceiverPicker.cpp)
aether_add_test_desktop_object(aether_test_tx_applet src/gui/TxApplet.cpp)
aether_add_test_desktop_object(aether_test_memory_browse_panel src/gui/MemoryBrowsePanel.cpp)
# The glass both this panel and the overlay menu draw; tests take the two together.
target_sources(aether_test_memory_browse_panel PRIVATE src/gui/PanMenuGlass.cpp src/gui/VfoFlagGlass.cpp)
aether_add_test_desktop_object(aether_test_atu_pre_tune_dialog src/gui/AtuPreTuneDialog.cpp)
aether_add_test_desktop_object(aether_test_adaptive_filter_controls src/gui/AdaptiveFilterControls.cpp)
aether_add_test_desktop_object(aether_test_smart_mtr_widget src/gui/SmartMtrWidget.cpp)
aether_add_test_desktop_object(aether_test_mode_filter_presets src/gui/ModeFilterPresets.cpp)
aether_add_test_desktop_object(aether_test_tuning_indicator_bar src/gui/TuningIndicatorBar.cpp)
aether_add_test_desktop_object(aether_test_phase_knob src/gui/PhaseKnob.cpp)
aether_add_test_desktop_object(aether_test_filter_passband_widget src/gui/FilterPassbandWidget.cpp)
aether_add_test_desktop_object(aether_test_meter_view_controller src/gui/MeterViewController.cpp)
aether_add_test_desktop_object(aether_test_vfo_display_defaults src/gui/VfoDisplayDefaults.cpp)
aether_add_test_desktop_object(aether_test_dsp_param_popup src/gui/DspParamPopup.cpp)
aether_add_test_desktop_object(aether_test_spectrum_overlay_wheel_guard src/gui/SpectrumOverlayWheelGuard.cpp)
aether_add_test_desktop_object(aether_test_tx_band_dialog src/gui/TxBandDialog.cpp)
# The light variant holds engine sources for tests that do NOT link aethercore,
# compiled with Qt and the source tree only. A test linking aethercore already
# has this code; a second copy is a second set of singletons, and the check at
# the end of this file refuses it.
function(aether_add_test_light_object name source)
    add_library(${name} OBJECT ${source})
    target_include_directories(${name} PRIVATE src)
    target_link_libraries(${name} PRIVATE ${ARGN})
    set_target_properties(${name} PROPERTIES AUTOMOC ON)
endfunction()
aether_add_test_light_object(aether_test_slice_model src/models/SliceModel.cpp Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Multimedia)
aether_add_test_light_object(aether_test_tx_coordinator src/core/TxCoordinator.cpp Qt6::Core Qt6::Gui Qt6::Widgets)
aether_add_test_light_object(aether_test_resampler src/core/Resampler.cpp Qt6::Core Qt6::Gui Qt6::Network Qt6::Multimedia)
target_include_directories(aether_test_resampler PRIVATE third_party/r8brain)
aether_add_test_light_object(aether_test_control_service src/core/control/ControlService.cpp Qt6::Core Qt6::Network)
target_compile_definitions(aether_test_control_service PRIVATE AETHERSDR_VERSION="${PROJECT_VERSION}")
aether_add_test_light_object(aether_test_meter_model src/models/MeterModel.cpp Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network)
target_include_directories(aether_test_meter_model PRIVATE third_party/sqlite)
aether_add_test_light_object(aether_test_digital_voice_mode_registry src/core/DigitalVoiceModeRegistry.cpp Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Multimedia)
aether_add_test_light_object(aether_test_shortcut_manager src/core/ShortcutManager.cpp Qt6::Core Qt6::Gui Qt6::Widgets)
target_include_directories(aether_test_shortcut_manager PRIVATE third_party/sqlite)
aether_add_test_light_object(aether_test_network_diagnostics src/core/NetworkDiagnostics.cpp Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Concurrent)
aether_add_test_light_object(aether_test_transmit_control_service src/core/control/TransmitControlService.cpp Qt6::Core Qt6::Network)
target_compile_definitions(aether_test_transmit_control_service PRIVATE AETHERSDR_VERSION="${PROJECT_VERSION}")
aether_add_test_light_object(aether_test_control_session src/core/control/ControlSession.cpp Qt6::Core Qt6::Network)
target_compile_definitions(aether_test_control_session PRIVATE AETHERSDR_VERSION="${PROJECT_VERSION}")
aether_add_test_light_object(aether_test_radio_tab_bar src/gui/RadioTabBar.cpp Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network)
target_include_directories(aether_test_radio_tab_bar PRIVATE third_party/sqlite)
aether_add_test_light_object(aether_test_qso_recorder src/core/QsoRecorder.cpp Qt6::Core Qt6::Gui Qt6::Network Qt6::Multimedia)
target_include_directories(aether_test_qso_recorder PRIVATE third_party/r8brain third_party/sqlite)
set(_aether_test_light_objects
    aether_test_slice_model
    aether_test_tx_coordinator
    aether_test_resampler
    aether_test_control_service
    aether_test_meter_model
    aether_test_digital_voice_mode_registry
    aether_test_shortcut_manager
    aether_test_network_diagnostics
    aether_test_transmit_control_service
    aether_test_control_session
    aether_test_radio_tab_bar
    aether_test_qso_recorder)

# The app's resources.qrc. OBJECT keeps rcc's static registrar in every test
# that takes it, so ":/..." resolves without Q_INIT_RESOURCE. radar.qrc and
# tests/*.qrc stay per test.
qt_add_resources(_aether_test_resources_cpp resources/resources.qrc)
add_library(aether_test_resources OBJECT ${_aether_test_resources_cpp})
target_link_libraries(aether_test_resources PRIVATE Qt6::Core)
set_target_properties(aether_test_resources PROPERTIES AUTOMOC OFF)
unset(_aether_test_resources_cpp)

# Each shared source, and resources.qrc, appears once outside comments: in
# its declaration above. A test that lists one again would compile it again.
# Scans this file's own text, as "Bound" below does.
file(READ "${CMAKE_CURRENT_LIST_FILE}" _aether_tests_text)
string(REGEX REPLACE "#[^\n]*" "" _aether_tests_text "${_aether_tests_text}")
foreach(_aether_shared_source IN ITEMS
        "\\$\\{AETHER_SETTINGS_SOURCES\\}"
        "src/core/LogManager\\.cpp"
        "src/core/AsyncLogWriter\\.cpp"
        "src/gui/DragValuePopup\\.cpp"
        "src/gui/FramelessResizer\\.cpp"
        "src/gui/FramelessWindowTitleBar\\.cpp"
        "src/gui/CanonWindow\\.cpp"
        "src/gui/CanonMessageBox\\.cpp"
        "src/gui/ModemChrome\\.cpp"
        "src/gui/PersistentDialog\\.cpp"
        "src/gui/SliceColorManager\\.cpp"
        "src/gui/SliceLabel\\.cpp"
        "src/core/ThemeManager\\.cpp"
        "src/core/ThemeSeedGenerated\\.cpp"
        "resources/resources\\.qrc"
        "src/gui/VfoWidget\\.cpp"
        "src/gui/DspAdvancedControls\\.cpp"
        "src/gui/RxApplet\\.cpp"
        "src/gui/SpectrumOverlayMenu\\.cpp"
        "src/models/SliceModel\\.cpp"
        "src/gui/ConnectionPanel\\.cpp"
        "src/gui/PhoneCwApplet\\.cpp"
        "src/gui/TxApplet\\.cpp"
        "src/gui/MemoryBrowsePanel\\.cpp"
        "src/gui/AtuPreTuneDialog\\.cpp"
        "src/gui/AdaptiveFilterControls\\.cpp"
        "src/core/control/ControlService\\.cpp"
        "src/gui/SmartMtrWidget\\.cpp"
        "src/models/MeterModel\\.cpp"
        "src/gui/TuningIndicatorBar\\.cpp"
        "src/core/ShortcutManager\\.cpp"
        "src/gui/PhaseKnob\\.cpp"
        "src/gui/MeterViewController\\.cpp"
        "src/core/control/TransmitControlService\\.cpp"
        "src/core/control/ControlSession\\.cpp"
        "src/gui/RadioTabBar\\.cpp"
        "src/gui/DspParamPopup\\.cpp"
        "src/core/QsoRecorder\\.cpp"
        "src/gui/TxBandDialog\\.cpp")
    string(REGEX MATCHALL "${_aether_shared_source}" _aether_shared_source_uses
           "${_aether_tests_text}")
    list(LENGTH _aether_shared_source_uses _aether_shared_source_count)
    if(NOT _aether_shared_source_count EQUAL 1)
        string(REPLACE "\\" "" _aether_shared_source "${_aether_shared_source}")
        message(FATAL_ERROR
            "tests/tests.cmake: ${_aether_shared_source} appears "
            "${_aether_shared_source_count} times outside comments; expected once, "
            "in its shared object declaration. A test takes it as "
            "$<TARGET_OBJECTS:aether_test_...> instead of compiling it again (see "
            "\"Shared objects\", \"Shared GUI and theme objects\" and \"Shared "
            "app-source objects\" at the top of this file).")
    endif()
endforeach()
unset(_aether_tests_text)
unset(_aether_shared_source)
unset(_aether_shared_source_uses)
unset(_aether_shared_source_count)

# ── Baseline: what existed before this file declared anything ────────────────
# Taken here, before the first target below, and subtracted again by the
# deferred retrofits near the end of this file ("Deferred retrofits"). The
# difference is every executable this file declares, with no list to maintain.
# Keep it above the first add_executable(); nothing else about its position
# matters.
get_property(_aether_targets_before_tests DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)

# ── aether_non_test_targets: everything the root declared before this file ───
# Built from the same baseline, so the production/test boundary has one
# definition. CI's Linux PR job builds this target. CI's macOS job builds it
# alongside its gate tests on PRs and main. Full Suite builds the Linux
# default graph on main. Default-built executables and libraries the root
# CMakeLists.txt declares above include(tests/tests.cmake) join without a CI
# edit. Custom targets and targets from add_subdirectory() build only when a collected
# target depends on them; everything declared in this file, tests and tools
# such as kiwi_directory_poc alike, is left out.
add_custom_target(aether_non_test_targets)
foreach(_tgt IN LISTS _aether_targets_before_tests)
    get_target_property(_tgt_type ${_tgt} TYPE)
    get_target_property(_tgt_excluded ${_tgt} EXCLUDE_FROM_ALL)
    # aether_test_* are this file's shared test objects, declared above the
    # baseline so the retrofits leave them alone; they are not production.
    if(_tgt_type MATCHES "^(EXECUTABLE|STATIC_LIBRARY|SHARED_LIBRARY|MODULE_LIBRARY|OBJECT_LIBRARY)$"
            AND NOT _tgt_excluded AND NOT _tgt MATCHES "^aether_test_")
        add_dependencies(aether_non_test_targets ${_tgt})
    endif()
endforeach()
unset(_tgt)
unset(_tgt_type)
unset(_tgt_excluded)

# ── Bound: the executables this file declares, by name ───────────────────────
# The other half of the baseline. "Declared in the root directory since the
# baseline" is this file's executables only while nothing else declares one
# there afterwards: the root file below its include(), or a file it includes
# there. The deferred retrofits would link the isolation object into such a
# target, and aetherdesktop_support too if it links aethercore and
# Qt6::Widgets. So the names are read from this file's own text, and
# aether_collect_test_executables() fails the configure step on an executable
# that is in the difference and not among them.
#
# That needs every add_executable() in this file to name its target literally,
# which all of them do. Bracket comments are not stripped here, so a retired
# declaration kept inside one still counts; that loosens the bound only by
# names that no longer exist.
file(READ "${CMAKE_CURRENT_LIST_FILE}" _aether_tests_listfile)
string(REGEX REPLACE "#[^\n]*" "" _aether_tests_listfile "${_aether_tests_listfile}")
string(REGEX MATCHALL "add_executable[ \t\r\n]*\\([ \t\r\n]*[A-Za-z0-9_.+-]+"
       _aether_executables_declared_here "${_aether_tests_listfile}")
string(REGEX REPLACE "add_executable[ \t\r\n]*\\([ \t\r\n]*" ""
       _aether_executables_declared_here "${_aether_executables_declared_here}")
unset(_aether_tests_listfile)


# Typed producer PCM, queued lifetime and compatibility: QtCore only, no sockets.
add_executable(pcm_frame_test tests/pcm_frame_test.cpp)
target_include_directories(pcm_frame_test PRIVATE src)
target_link_libraries(pcm_frame_test PRIVATE Qt6::Core)
add_test(NAME pcm_frame_test COMMAND pcm_frame_test)
set_tests_properties(pcm_frame_test PROPERTIES TIMEOUT 30)

# Fixed decoder domains and selected receiver routes; no transport peer/device.
add_executable(decoder_pcm_adapter_test tests/decoder_pcm_adapter_test.cpp)
target_link_libraries(decoder_pcm_adapter_test PRIVATE aethercore Qt6::Core)
add_test(NAME decoder_pcm_adapter_test COMMAND decoder_pcm_adapter_test)
set_tests_properties(decoder_pcm_adapter_test PROPERTIES TIMEOUT 30)

add_executable(decoder_audio_routing_test tests/decoder_audio_routing_test.cpp)
target_link_libraries(decoder_audio_routing_test PRIVATE aethercore Qt6::Core)
add_test(NAME decoder_audio_routing_test COMMAND decoder_audio_routing_test)
set_tests_properties(decoder_audio_routing_test PROPERTIES TIMEOUT 30)

# Data2G receive-only monitor (RFC #7159): the vendored core's own Engine
# transmits a broadcast frame; the AetherSDR adapter decodes it from 24 kHz
# float32 fed in uneven chunks. Links the core directly as well, for the
# transmitting half only.
if(ENABLE_DATA2G)
    add_executable(data2g_monitor_test tests/data2g_monitor_test.cpp)
    target_link_libraries(data2g_monitor_test PRIVATE aether_hfdata aether_data2g_core)
    add_test(NAME data2g_monitor_test COMMAND data2g_monitor_test)
    set_tests_properties(data2g_monitor_test PROPERTIES TIMEOUT 120)

    # The threaded model on the same signal: injected PCM, the real worker
    # thread, no radio fixture. The model source is compiled in rather than
    # taken from aethercore, so the binary carries one copy of the core.
    add_executable(data2g_receive_model_test
        tests/data2g_receive_model_test.cpp
        src/models/Data2gReceiveModel.cpp
    )
    target_include_directories(data2g_receive_model_test PRIVATE src)
    target_compile_definitions(data2g_receive_model_test PRIVATE HAVE_DATA2G)
    target_link_libraries(data2g_receive_model_test PRIVATE
        aether_hfdata aether_data2g_core Qt6::Core)
    add_test(NAME data2g_receive_model_test COMMAND data2g_receive_model_test)
    set_tests_properties(data2g_receive_model_test PROPERTIES TIMEOUT 120)

    # The connected-mode adapter against a second station; no radio (RFC #7159 Stage 2).
    add_executable(data2g_session_test tests/data2g_session_test.cpp)
    target_link_libraries(data2g_session_test PRIVATE aether_hfdata aether_data2g_core)
    add_test(NAME data2g_session_test COMMAND data2g_session_test)
    # About 45 s plain and 5 min under ASan + UBSan on a fast desktop.
    set_tests_properties(data2g_session_test PROPERTIES TIMEOUT 2400)

    # The admission gate: the real worker thread, a fake transmitter, a second
    # station, and a clock the test owns. No radio fixture.
    add_executable(data2g_session_model_test
        tests/data2g_session_model_test.cpp
        src/models/Data2gSessionModel.cpp
    )
    target_include_directories(data2g_session_model_test PRIVATE src)
    target_compile_definitions(data2g_session_model_test PRIVATE HAVE_DATA2G)
    target_link_libraries(data2g_session_model_test PRIVATE
        aether_hfdata aether_data2g_core Qt6::Core)
    add_test(NAME data2g_session_model_test COMMAND data2g_session_model_test)
    # About 30 s plain and 5 min under ASan + UBSan on a fast desktop.
    set_tests_properties(data2g_session_model_test PROPERTIES TIMEOUT 2400)

    # A recording the adapter did not make: two upstream data2g-host 0.4.3
    # processes working each other, held to upstream data2g-monitor's reading.
    add_executable(data2g_replay_test tests/data2g_replay_test.cpp)
    target_link_libraries(data2g_replay_test PRIVATE aether_hfdata aether_data2g_core)
    add_test(NAME data2g_replay_test COMMAND data2g_replay_test
        "${CMAKE_SOURCE_DIR}/tests/fixtures/data2g/session-0.4.3.wav")
    set_tests_properties(data2g_replay_test PROPERTIES TIMEOUT 120)
endif()

# Injected typed PCM and the real modem worker; no sockets, sound device or RF.
add_executable(ax25_receive_model_test tests/ax25_receive_model_test.cpp)
target_link_libraries(ax25_receive_model_test PRIVATE aethercore Qt6::Core)
add_test(NAME ax25_receive_model_test COMMAND ax25_receive_model_test)
set_tests_properties(ax25_receive_model_test PROPERTIES TIMEOUT 60)

# CW waveform at the selected pre-monitor boundary; no decoder, socket or TX.
add_executable(cw_pcm_consumer_test tests/cw_pcm_consumer_test.cpp)
target_link_libraries(cw_pcm_consumer_test PRIVATE aethercore Qt6::Core)
add_test(NAME cw_pcm_consumer_test COMMAND cw_pcm_consumer_test)
set_tests_properties(cw_pcm_consumer_test PROPERTIES TIMEOUT 60)

add_executable(rtty_decoder_pcm_test tests/rtty_decoder_pcm_test.cpp)
target_link_libraries(rtty_decoder_pcm_test PRIVATE aethercore Qt6::Core)
add_test(NAME rtty_decoder_pcm_test COMMAND rtty_decoder_pcm_test)
set_tests_properties(rtty_decoder_pcm_test PROPERTIES TIMEOUT 30)
add_test(NAME rtty_decoder_pcm_fldigi_test COMMAND rtty_decoder_pcm_test fldigi)
set_tests_properties(rtty_decoder_pcm_fldigi_test PROPERTIES TIMEOUT 120)

# fldigi's RTTY modulator port: its tones, its framing and its echo, and read back by fldigi's receive
# port, in memory. No radio, sound device or TX path (#7814).
add_executable(fldigi_rtty_mod_test tests/fldigi_rtty_mod_test.cpp)
target_link_libraries(fldigi_rtty_mod_test PRIVATE aethercore Qt6::Core)
add_test(NAME fldigi_rtty_mod_test COMMAND fldigi_rtty_mod_test)
set_tests_properties(fldigi_rtty_mod_test PROPERTIES TIMEOUT 60)

# RTTY copy benchmark: replays a recording through a pane decoder (RttyRxModel).
# not registered: opt-in benchmark that needs a user-supplied recording, given as a path at run time.
add_executable(rtty_replay EXCLUDE_FROM_ALL tools/rtty_replay.cpp)
target_link_libraries(rtty_replay PRIVATE aethercore Qt6::Core)

# Actual backend/model/audio/parser wiring with injected PCM; binds no sockets.
add_executable(pcm_compatibility_test tests/pcm_compatibility_test.cpp)
target_link_libraries(pcm_compatibility_test PRIVATE aethercore Qt6::Core)
add_test(NAME pcm_compatibility_test COMMAND pcm_compatibility_test)
set_tests_properties(pcm_compatibility_test PROPERTIES TIMEOUT 60)

add_executable(speaker_frame_queue_test tests/speaker_frame_queue_test.cpp)
target_include_directories(speaker_frame_queue_test PRIVATE src)
target_link_libraries(speaker_frame_queue_test PRIVATE Qt6::Core)
add_test(NAME speaker_frame_queue_test COMMAND speaker_frame_queue_test)
set_tests_properties(speaker_frame_queue_test PROPERTIES TIMEOUT 30)

# CwDecoder public lifecycle/configuration race regression. Generated 24 kHz
# stereo float CW drives the real worker/GGMorse path; no sockets or radio.
add_executable(cw_decoder_parameters_test
    tests/cw_decoder_parameters_test.cpp
    src/core/CwDecoder.cpp
    ${GGMORSE_SOURCES}
)
target_include_directories(cw_decoder_parameters_test PRIVATE
    src src/core third_party/ggmorse/include third_party/ggmorse/src)
target_link_libraries(cw_decoder_parameters_test PRIVATE Qt6::Core)
add_test(NAME cw_decoder_parameters_test COMMAND cw_decoder_parameters_test)
set_tests_properties(cw_decoder_parameters_test PROPERTIES TIMEOUT 60)

# Real worker decoding and typed lease retirement, without sockets or hardware.
add_executable(cw_decoder_pcm_lifecycle_test
    tests/cw_decoder_pcm_lifecycle_test.cpp
    src/core/CwDecoder.cpp
    ${GGMORSE_SOURCES}
)
target_include_directories(cw_decoder_pcm_lifecycle_test PRIVATE
    src src/core third_party/ggmorse/include third_party/ggmorse/src)
target_link_libraries(cw_decoder_pcm_lifecycle_test PRIVATE Qt6::Core)
add_test(NAME cw_decoder_pcm_lifecycle_test COMMAND cw_decoder_pcm_lifecycle_test)
set_tests_properties(cw_decoder_pcm_lifecycle_test PROPERTIES TIMEOUT 120)

# Socket/device-free production RX queue, processing-domain and output checks.
add_executable(audio_engine_rates_test tests/audio_engine_rates_test.cpp)
target_link_libraries(audio_engine_rates_test PRIVATE aethercore Qt6::Core)
# Each invocation retains a bounded scenario instead of accumulating every
# DSP initialization and effect comparison under one sanitizer timeout.
foreach(_case IN ITEMS rateMatrix bandwidthAndMono negotiatedSpeakerOutput
        negotiationOpenFailure monoDeviceAndRetry negotiationLifetimeAndCoalescing auxiliaryAcrossNegotiation
        transitionsAndRejection queueBudgetsAndDeviceTransitions lineOutDrainCatchUp
        effects-bypass effects-EQ
        effects-NR2 effects-RN2 effects-NR4 effects-DFNR effects-MNR kiwiDeviceRateMatrix
        processingStateReset legacyReplacementAndKiwiReset fixedProcessingDomains overflowPreservesDspHistory kiwiOverflowPreservesDspHistory revokedDelayReduction steadyOutputOverflowFade rawOverflowFade boundedNrTrim delayedOverflowBounded recordingFeed recordingFeedDuringReceiveSync)
    add_test(NAME audio_engine_rates_${_case}_test
        COMMAND audio_engine_rates_test --case=${_case})
    set_tests_properties(audio_engine_rates_${_case}_test PROPERTIES TIMEOUT 120)
endforeach()

# The pre-NR fan-out Copy Assist's "unprocessed audio" tap subscribes to
# (RFC #4861). Same socket-free engine seam as audio_engine_rates_test; pins
# that the emit sits ABOVE the NR early-return, which no other test covers.
add_executable(asr_pre_dsp_emit_test tests/asr_pre_dsp_emit_test.cpp)
target_include_directories(asr_pre_dsp_emit_test PRIVATE src tests)
target_link_libraries(asr_pre_dsp_emit_test PRIVATE aethercore Qt6::Core)
add_test(NAME asr_pre_dsp_emit_test COMMAND asr_pre_dsp_emit_test)
set_tests_properties(asr_pre_dsp_emit_test PROPERTIES TIMEOUT 120)

# RX BYPASS snapshots and restores the running AetherNR method along with the
# chain stages (#5913); enable flags only, no sockets/devices.
add_executable(audio_engine_rx_bypass_nr_test tests/audio_engine_rx_bypass_nr_test.cpp)
target_link_libraries(audio_engine_rx_bypass_nr_test PRIVATE aethercore Qt6::Core)
add_test(NAME audio_engine_rx_bypass_nr_test COMMAND audio_engine_rx_bypass_nr_test)
set_tests_properties(audio_engine_rx_bypass_nr_test PROPERTIES TIMEOUT 120)

# Production auxiliary ingress/retirement versus DSP initialization; no sockets/devices.
add_executable(audio_engine_pcm_lifetime_test tests/audio_engine_pcm_lifetime_test.cpp)
target_link_libraries(audio_engine_pcm_lifetime_test PRIVATE aethercore Qt6::Core)
add_test(NAME audio_engine_pcm_lifetime_test COMMAND audio_engine_pcm_lifetime_test)
set_tests_properties(audio_engine_pcm_lifetime_test PROPERTIES TIMEOUT 120)

# #7078: a disconnect or withdrawn seam route clears the missing-input flag.
add_executable(audio_engine_tx_input_missing_test tests/audio_engine_tx_input_missing_test.cpp)
target_link_libraries(audio_engine_tx_input_missing_test PRIVATE aethercore Qt6::Core)
add_test(NAME audio_engine_tx_input_missing_test COMMAND audio_engine_tx_input_missing_test)
set_tests_properties(audio_engine_tx_input_missing_test PROPERTIES TIMEOUT 120)

# The quiet-microphone capture peak is measured only while we transmit, from the
# key on. Real engine through the friend seam; no capture device or socket.
add_executable(audio_engine_mic_capture_peak_test tests/audio_engine_mic_capture_peak_test.cpp)
target_link_libraries(audio_engine_mic_capture_peak_test PRIVATE aethercore Qt6::Core)
add_test(NAME audio_engine_mic_capture_peak_test COMMAND audio_engine_mic_capture_peak_test)
set_tests_properties(audio_engine_mic_capture_peak_test PROPERTIES TIMEOUT 120)

# #5687 follow-up: managed Kiwi sources must actually be given an NNR filter.
# Drives the real DSP initializer through the friend seam; no sockets/devices.
add_executable(nnr_external_source_test tests/nnr_external_source_test.cpp)
target_include_directories(nnr_external_source_test PRIVATE src tests)
target_link_libraries(nnr_external_source_test PRIVATE aethercore Qt6::Core)
add_test(NAME nnr_external_source_test COMMAND nnr_external_source_test)
set_tests_properties(nnr_external_source_test PROPERTIES TIMEOUT 120)

# #5687 follow-up: nnrModel() must converge on the slot WDSP actually applied.
# Drives the real RX path against a QBuffer sink; no sockets/devices.
add_executable(nnr_model_publication_test tests/nnr_model_publication_test.cpp)
target_include_directories(nnr_model_publication_test PRIVATE src tests)
target_link_libraries(nnr_model_publication_test PRIVATE aethercore Qt6::Core)
add_test(NAME nnr_model_publication_test COMMAND nnr_model_publication_test)
set_tests_properties(nnr_model_publication_test PROPERTIES TIMEOUT 120)

# The main RX's NNR moves to WDSP's CW-trained slots in CW modes while
# nnrModel() and the persisted choice stay Standard/Premium.
add_executable(nnr_cw_model_test tests/nnr_cw_model_test.cpp)
target_include_directories(nnr_cw_model_test PRIVATE src tests)
target_link_libraries(nnr_cw_model_test PRIVATE aethercore Qt6::Core)
add_test(NAME nnr_cw_model_test COMMAND nnr_cw_model_test)
set_tests_properties(nnr_cw_model_test PROPERTIES TIMEOUT 120)

add_executable(rx_client_effects_test tests/rx_client_effects_test.cpp
    src/core/RxClientEffects.cpp src/core/ClientEq.cpp src/core/ClientGate.cpp
    src/core/ClientComp.cpp src/core/ClientTube.cpp
    src/core/ClientPudu.cpp src/core/ClientPhaseRotator.cpp)
target_include_directories(rx_client_effects_test PRIVATE src)
add_test(NAME rx_client_effects_test COMMAND rx_client_effects_test)
set_tests_properties(rx_client_effects_test PROPERTIES TIMEOUT 30)

# Pure shared-capture geometry policy: no sockets, settings, DSP or hardware.
# Socket-free complete capture transaction, including injected USB failures.
add_executable(rtl_capture_transaction_test
    tests/rtl_capture_transaction_test.cpp
    src/core/backends/rtl/RtlCaptureTransaction.cpp
    src/core/SharedCapturePolicy.cpp
)
target_include_directories(rtl_capture_transaction_test PRIVATE src)
target_link_libraries(rtl_capture_transaction_test PRIVATE Qt6::Core)
set_target_properties(rtl_capture_transaction_test PROPERTIES AUTOMOC OFF)
add_test(NAME rtl_capture_transaction_test COMMAND rtl_capture_transaction_test)

# Genuine FFT-bin viewport geometry, no sockets, settings or hardware.
add_executable(rtl_viewport_test tests/rtl_viewport_test.cpp)
target_include_directories(rtl_viewport_test PRIVATE src)
set_target_properties(rtl_viewport_test PROPERTIES AUTOMOC OFF)
add_test(NAME rtl_viewport_test COMMAND rtl_viewport_test)

add_executable(shared_capture_policy_test
    tests/shared_capture_policy_test.cpp
    src/core/SharedCapturePolicy.cpp
)
target_include_directories(shared_capture_policy_test PRIVATE src)
set_target_properties(shared_capture_policy_test PROPERTIES AUTOMOC OFF)
add_test(NAME shared_capture_policy_test COMMAND shared_capture_policy_test)

# ── AetherD control protocol tests ───────────────────────────────────────────
# AetherD control protocol v1: transport-neutral envelope validation and
# fail-closed structural limits. QtCore only; no daemon/socket/model dependency.
add_executable(control_protocol_codec_test
    tests/control_protocol_codec_test.cpp
    src/core/control/ControlProtocolCodec.cpp
)
target_include_directories(control_protocol_codec_test PRIVATE src)
target_link_libraries(control_protocol_codec_test PRIVATE Qt6::Core)
add_test(NAME control_protocol_codec_test COMMAND control_protocol_codec_test)

# AetherD data plane, first slice: one subscriber's latest-frame-wins spectrum
# tap and its binary frame codec. QtCore only; no socket, model or backend.
add_executable(control_spectrum_frame_tap_test
    tests/control_spectrum_frame_tap_test.cpp
    src/core/control/SpectrumFrameTap.cpp
)
target_include_directories(control_spectrum_frame_tap_test PRIVATE src)
target_link_libraries(control_spectrum_frame_tap_test PRIVATE Qt6::Core)
add_test(NAME control_spectrum_frame_tap_test COMMAND control_spectrum_frame_tap_test)

# Socket-free session authorization and revocation; only the real protocol
# service/store/session are compiled. No sockets, radio models, or settings.
add_executable(control_authorization_test
    src/core/control/RadioConnectionTarget.h
    tests/control_authorization_test.cpp
    src/core/control/ControlProtocolCodec.cpp
    src/core/control/ControlResourceStore.cpp
    $<TARGET_OBJECTS:aether_test_control_service>
    src/core/control/ControlPairing.cpp
    $<TARGET_OBJECTS:aether_test_control_session>
    src/core/control/ControlCredentials.cpp
    src/core/control/ControlCredentialVault.cpp # no HAVE_KEYCHAIN: unavailable path, never opens OS vault
)
target_include_directories(control_authorization_test PRIVATE src)
target_compile_definitions(control_authorization_test PRIVATE
    AETHERSDR_VERSION="${PROJECT_VERSION}")
target_link_libraries(control_authorization_test PRIVATE Qt6::Core)
add_test(NAME control_authorization_test COMMAND control_authorization_test)

# Paired clients at run time through the real VaultPairingIssuer and vault
# adapter, with in-memory QtKeychain jobs (no OS vault, sockets or radio):
# vault-first revoke, local identities never removable, a refused write keeps
# the client, a revoke queued behind a pairing write.
add_executable(control_remote_clients_vault_test
    tests/control_remote_clients_vault_test.cpp
    tests/fakes/qt6keychain/keychain.h
    src/core/control/ControlCredentials.cpp
    src/core/control/ControlCredentialVault.cpp
    src/core/control/ControlCredentialProvisioner.cpp
    src/core/control/VaultPairingIssuer.cpp
)
target_include_directories(control_remote_clients_vault_test BEFORE PRIVATE tests/fakes src)
target_compile_definitions(control_remote_clients_vault_test PRIVATE HAVE_KEYCHAIN)
target_link_libraries(control_remote_clients_vault_test PRIVATE Qt6::Core)
if(WIN32)
    target_link_libraries(control_remote_clients_vault_test PRIVATE advapi32)
endif()
add_test(NAME control_remote_clients_vault_test COMMAND control_remote_clients_vault_test)

# Production native-vault adapter with in-memory QtKeychain jobs: no OS vault,
# sockets, settings or radio. Pins fallback prohibition and async lifetimes.
# The fake models QtKeychain 0.17.0's job contract; its header documents the
# upstream source and deliberate fault-injection differences to recheck on upgrades.
add_executable(control_credential_vault_test
    tests/control_credential_vault_test.cpp
    src/aetherd/CredentialStartup.cpp
    tests/fakes/qt6keychain/keychain.h
    src/core/control/ControlCredentials.cpp
    src/core/control/ControlCredentialVault.cpp
    src/core/control/ControlCredentialProvisioner.cpp
    src/core/control/LocalCredentialHandshake.cpp
)
target_include_directories(control_credential_vault_test BEFORE PRIVATE tests/fakes src)
target_compile_definitions(control_credential_vault_test PRIVATE HAVE_KEYCHAIN)
target_link_libraries(control_credential_vault_test PRIVATE Qt6::Core)
if(WIN32)
    target_link_libraries(control_credential_vault_test PRIVATE advapi32)
endif()
add_test(NAME control_credential_vault_test COMMAND control_credential_vault_test)

# Socket-free production input pump and terminal session lifetime, coupled to
# the real grant manager/coordinator with injected qualification. No firmware
# peer, radio model, socket, settings or RF; injected callbacks transport bytes.
add_executable(control_transport_lifecycle_test
    tests/control_transport_lifecycle_test.cpp
    src/core/control/RadioConnectionTarget.h
    src/core/control/ControlProtocolCodec.cpp
    src/core/control/ControlResourceStore.cpp
    $<TARGET_OBJECTS:aether_test_control_service>
    src/core/control/ControlPairing.cpp
    $<TARGET_OBJECTS:aether_test_control_session>
    src/core/control/ControlCredentials.cpp
    src/core/control/ControlInputPump.cpp
    src/core/TxCoordinator.cpp
    src/core/TxGrantManager.cpp
)
target_include_directories(control_transport_lifecycle_test PRIVATE src)
target_compile_definitions(control_transport_lifecycle_test PRIVATE AETHERSDR_VERSION="${PROJECT_VERSION}")
target_link_libraries(control_transport_lifecycle_test PRIVATE Qt6::Core)
add_test(NAME control_transport_lifecycle_test COMMAND control_transport_lifecycle_test)

# Socket-free captured Flex PTT transitions and exact operation/stop identity.
# No radio, simulator peer, socket, settings, or RF. Passing is NOT transport
# qualification: real transport/firmware convergence is checked separately.
add_executable(flex_ptt_stop_tracker_test
    tests/flex_ptt_stop_tracker_test.cpp
    src/core/backends/flex/FlexPttStopTracker.cpp
    $<TARGET_OBJECTS:aether_test_tx_coordinator>
)
target_include_directories(flex_ptt_stop_tracker_test PRIVATE src)
target_link_libraries(flex_ptt_stop_tracker_test PRIVATE Qt6::Core)
add_test(NAME flex_ptt_stop_tracker_test COMMAND flex_ptt_stop_tracker_test)

# Socket-free production terminal-write composition; captured status inputs,
# injected writer only. No socket or simulated firmware peer.
add_executable(flex_ptt_wire_session_test
    tests/flex_ptt_wire_session_test.cpp
    src/core/backends/flex/FlexPttWireSession.cpp
    src/core/backends/flex/FlexPttStopTracker.cpp
    $<TARGET_OBJECTS:aether_test_tx_coordinator>)
target_include_directories(flex_ptt_wire_session_test PRIVATE src)
target_link_libraries(flex_ptt_wire_session_test PRIVATE Qt6::Core)
add_test(NAME flex_ptt_wire_session_test COMMAND flex_ptt_wire_session_test)

# Socket-free protocol -> real grants/coordinator -> injected typed target.
add_executable(control_transmit_service_test
    tests/control_transmit_service_test.cpp
    src/core/control/RadioConnectionTarget.h
    src/core/control/TransmitControlTarget.h
    $<TARGET_OBJECTS:aether_test_transmit_control_service>
    $<TARGET_OBJECTS:aether_test_control_service>
    src/core/control/ControlPairing.cpp
    $<TARGET_OBJECTS:aether_test_control_session>
    src/core/control/ControlCredentials.cpp
    src/core/control/ControlProtocolCodec.cpp
    src/core/control/ControlResourceStore.cpp
    src/core/TxCoordinator.cpp
    src/core/TxGrantManager.cpp)
target_include_directories(control_transmit_service_test PRIVATE src)
target_compile_definitions(control_transmit_service_test PRIVATE AETHERSDR_VERSION="${PROJECT_VERSION}")
target_link_libraries(control_transmit_service_test PRIVATE Qt6::Core)
add_test(NAME control_transmit_service_test COMMAND control_transmit_service_test)

# Remote clients' scoped credentials (aetherd-remote-clients.md): the scope is
# the grant on a network session, local and remote identities never cross, and
# a network session never reaches transmit. Socket-free.
add_executable(control_remote_scope_test
    tests/control_remote_scope_test.cpp
    src/core/control/RadioConnectionTarget.h
    src/core/control/TransmitControlTarget.h
    $<TARGET_OBJECTS:aether_test_transmit_control_service>
    $<TARGET_OBJECTS:aether_test_control_service>
    src/core/control/ControlPairing.cpp
    $<TARGET_OBJECTS:aether_test_control_session>
    src/core/control/ControlCredentials.cpp
    src/core/control/ControlCredentialVault.cpp
    src/core/control/ControlProtocolCodec.cpp
    src/core/control/ControlResourceStore.cpp
    src/core/TxCoordinator.cpp
    src/core/TxGrantManager.cpp)
target_include_directories(control_remote_scope_test PRIVATE src)
target_compile_definitions(control_remote_scope_test PRIVATE AETHERSDR_VERSION="${PROJECT_VERSION}")
target_link_libraries(control_remote_scope_test PRIVATE Qt6::Core)
add_test(NAME control_remote_scope_test COMMAND control_remote_scope_test)

# Remote-client pairing (aetherd-remote-clients.md §3): the code, its check
# digits, expiry and attempt limit; pairing.begin only locally with control;
# pairing.complete only before hello on the TLS listener, through a deferred
# reply; the paired token's scope; v2 vault names; endpoint rules. Binds no
# socket (the listener's refusals happen before any bind).
add_executable(control_remote_pairing_test tests/control_remote_pairing_test.cpp)
target_include_directories(control_remote_pairing_test PRIVATE src)
target_link_libraries(control_remote_pairing_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME control_remote_pairing_test COMMAND control_remote_pairing_test)

# aetherd's LAN advertisement (aetherd-remote-backend.md §1): the probe format,
# the reply's contents and size, the rate bound, and the source-address and
# WireGuard-interface filters, socket-free; then one probe over 127.0.0.1 to a
# responder bound on an EPHEMERAL port (never the fixed 4996). Skips (77) when
# it cannot bind.
add_executable(aetherd_discovery_responder_test tests/aetherd_discovery_responder_test.cpp)
target_include_directories(aetherd_discovery_responder_test PRIVATE src)
target_link_libraries(aetherd_discovery_responder_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME aetherd_discovery_responder_test COMMAND aetherd_discovery_responder_test)
set_tests_properties(aetherd_discovery_responder_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)

# Current-user local transport plus the first-request handshake. This test
# binds the production QLocalServer socket and proves that the Stage-3 surface
# grants observation only; no control or transmit capability may appear.
add_executable(local_control_server_test
    tests/local_control_server_test.cpp
)
target_include_directories(local_control_server_test PRIVATE src)
target_link_libraries(local_control_server_test PRIVATE
    aethercore Qt6::Core Qt6::Network)
add_test(NAME local_control_server_test COMMAND local_control_server_test)

# The app serving aetherd's local control endpoint (--control-socket,
# docs/aetherd-app-control-socket.md). Binds a current-user QLocalServer named
# app-ctl-<random> and fails immediately if the endpoint cannot be reserved.
add_executable(app_control_host_test tests/app_control_host_test.cpp)
target_include_directories(app_control_host_test PRIVATE src tests)
target_link_libraries(app_control_host_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME app_control_host_test COMMAND app_control_host_test)

# Opaque byte relay pump/state machine (CTR2 TCP proxy prototype) with
# injected scripted transports; binds no sockets.
add_executable(byte_relay_test tests/byte_relay_test.cpp)
target_include_directories(byte_relay_test PRIVATE src)
target_link_libraries(byte_relay_test PRIVATE aethercore Qt6::Core)
add_test(NAME byte_relay_test COMMAND byte_relay_test)

# VPN source-path resolver family rules. Socket-free (reads the interface list only).
add_executable(network_path_resolver_test tests/network_path_resolver_test.cpp)
target_include_directories(network_path_resolver_test PRIVATE src)
target_link_libraries(network_path_resolver_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME network_path_resolver_test COMMAND network_path_resolver_test)

# Unicast-endpoint helpers (IPv4/IPv6 radio address, bracketed endpoint text). Socket-free.
add_executable(unicast_endpoint_test tests/unicast_endpoint_test.cpp)
target_include_directories(unicast_endpoint_test PRIVATE src)
target_link_libraries(unicast_endpoint_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME unicast_endpoint_test COMMAND unicast_endpoint_test)

# CTR2 relay model: the destination is only the radio the owner pushes in, and
# every unusable case keeps Start disabled with its reason. Every model gets an
# injected USB backend (no HID device is enumerated or opened). One case,
# testSeveralDevicesAtOnce, binds a 127.0.0.1 ephemeral TCP listener (a generic
# byte peer standing in for the radio endpoint the relays connect to); no radio
# protocol or firmware stand-in. Exit 77 when loopback cannot be bound.
add_executable(ctr2_proxy_model_test tests/ctr2_proxy_model_test.cpp)
target_include_directories(ctr2_proxy_model_test PRIVATE src tests)
target_link_libraries(ctr2_proxy_model_test PRIVATE aethercore Qt6::Core Qt6::Network)
# The udev rule must grant exactly the devices the app recognises as a CTR2.
target_compile_definitions(ctr2_proxy_model_test PRIVATE
    AETHER_CTR2_UDEV_RULES="${CMAKE_CURRENT_LIST_DIR}/../packaging/linux/70-aethersdr-ctr2.rules")
add_test(NAME ctr2_proxy_model_test COMMAND ctr2_proxy_model_test)
set_tests_properties(ctr2_proxy_model_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# Socket-free CLOSED retention: injected HID output and an inert QTcpSocket
# whose connectToHost() only queues an injected refusal; no socket is opened.
add_executable(ctr2_usb_closed_retention_test tests/ctr2_usb_closed_retention_test.cpp)
target_include_directories(ctr2_usb_closed_retention_test PRIVATE src)
target_link_libraries(ctr2_usb_closed_retention_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME ctr2_usb_closed_retention_test COMMAND ctr2_usb_closed_retention_test)

# CTR2 USB link codec (wire format v0): published known-answer vectors, round
# trips and fail-closed reassembly over in-memory 8-byte reports. No device,
# no sockets.
add_executable(ctr2_hid_framing_test tests/ctr2_hid_framing_test.cpp)
target_include_directories(ctr2_hid_framing_test PRIVATE src tests)
target_link_libraries(ctr2_hid_framing_test PRIVATE aethercore Qt6::Core)
add_test(NAME ctr2_hid_framing_test COMMAND ctr2_hid_framing_test)

# Tuning indicator estimator (#1494): tone reading, search window, and the
# confidence rule (weak / absent / wandering / competing -> no signal), on
# constructed tones and frames; then TuningIndicatorModel on RadioModel with
# an injected backend (no socket, no TX transport): CW/CWL mapping, the
# transmit blank and the reset on retune.
add_executable(tuning_estimator_test tests/tuning_estimator_test.cpp)
target_include_directories(tuning_estimator_test PRIVATE src tests)
target_link_libraries(tuning_estimator_test PRIVATE aethercore Qt6::Core)
add_test(NAME tuning_estimator_test COMMAND tuning_estimator_test)
set_tests_properties(tuning_estimator_test PROPERTIES TIMEOUT 120)

# Global HIDAPI discovery/open state under concurrent churn; fake HID symbols,
# no hardware or sockets. Includes production analyzer enumeration/open calls
# and remains in the default sanitizer test graph.
if(HIDAPI_FOUND)
    add_executable(hid_discovery_test
        tests/hid_discovery_test.cpp
        src/core/HidDiscovery.cpp
        src/core/RigExpertHidTransport.cpp
        src/core/RigExpertHidTransport.h)
    target_include_directories(hid_discovery_test PRIVATE src ${HIDAPI_NORMALIZED_INCLUDE_DIRS})
    target_compile_definitions(hid_discovery_test PRIVATE HAVE_HIDAPI)
    target_link_libraries(hid_discovery_test PRIVATE Qt6::Core)
    add_test(NAME hid_discovery_test COMMAND hid_discovery_test)
    set_tests_properties(hid_discovery_test PROPERTIES TIMEOUT 30)
endif()

# MIT firmware reference for the CTR2 USB link, compiled as C99, held to the
# same vectors and cross-checked against the application codec both ways.
add_executable(ctr2_hid_reference_test
    tests/ctr2_hid_reference_test.cpp
    tools/ctr2-firmware-reference/ctr2_link.c)
set_source_files_properties(tools/ctr2-firmware-reference/ctr2_link.c
    PROPERTIES LANGUAGE C)
set_property(TARGET ctr2_hid_reference_test PROPERTY C_STANDARD 99)
target_include_directories(ctr2_hid_reference_test PRIVATE
    src tests tools/ctr2-firmware-reference)
target_link_libraries(ctr2_hid_reference_test PRIVATE aethercore Qt6::Core)
add_test(NAME ctr2_hid_reference_test COMMAND ctr2_hid_reference_test)

# CTR2 firmware updates against a simulated device whose side of the link
# runs the MIT firmware reference: success (stop-and-wait and windowed), a
# slow re-enumeration, a rejected image, no Firmware extension, no answer, a
# rollback to the old image, and cancel mid-transfer. No hidapi, no sockets.
add_executable(ctr2_firmware_updater_test
    tests/ctr2_firmware_updater_test.cpp
    tools/ctr2-firmware-reference/ctr2_link.c)
set_source_files_properties(tools/ctr2-firmware-reference/ctr2_link.c
    TARGET_DIRECTORY ctr2_firmware_updater_test PROPERTIES LANGUAGE C)
set_property(TARGET ctr2_firmware_updater_test PROPERTY C_STANDARD 99)
target_include_directories(ctr2_firmware_updater_test PRIVATE
    src tests tools/ctr2-firmware-reference)
target_link_libraries(ctr2_firmware_updater_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME ctr2_firmware_updater_test COMMAND ctr2_firmware_updater_test)
set_tests_properties(ctr2_firmware_updater_test PROPERTIES TIMEOUT 120)

# EspFirmwareManifest and EspFirmwareInstaller against an in-memory flash:
# protected regions are never written, a device that is not the manifest's is
# left untouched, start rewrites only the boot selection, backups restore.
add_executable(esp_firmware_installer_test tests/esp_firmware_installer_test.cpp)
target_include_directories(esp_firmware_installer_test PRIVATE src)
target_link_libraries(esp_firmware_installer_test PRIVATE aethercore Qt6::Core)
add_test(NAME esp_firmware_installer_test COMMAND esp_firmware_installer_test)

# EspFirmwareJob against a flash in memory: it acts only on the device the
# operator confirmed (by MAC, before any write), and refuses an unreadable MAC.
add_executable(esp_firmware_job_test tests/esp_firmware_job_test.cpp)
target_include_directories(esp_firmware_job_test PRIVATE src)
target_link_libraries(esp_firmware_job_test PRIVATE aethercore Qt6::Core)
add_test(NAME esp_firmware_job_test COMMAND esp_firmware_job_test)

# FirmwareInstallModel acts only on the device the operator confirmed:
# injected device lists and an in-memory flash; no serial port, no network.
add_executable(firmware_install_model_test tests/firmware_install_model_test.cpp)
target_include_directories(firmware_install_model_test PRIVATE src tests)
target_link_libraries(firmware_install_model_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME firmware_install_model_test COMMAND firmware_install_model_test)

# The CTR2-Max's own firmware from Lynovation's file: only an intact CTR2-Max
# image is taken, only app0 and one boot-selection sector are written, laid
# out by the unit's own table (5 or 8 rows), and the window's flow waits for
# download mode and backs up first. Synthetic images, in-memory flash.
add_executable(ctr2max_stock_firmware_test tests/ctr2max_stock_firmware_test.cpp)
target_include_directories(ctr2max_stock_firmware_test PRIVATE src tests)
target_link_libraries(ctr2max_stock_firmware_test PRIVATE aethercore aether_monocypher Qt6::Core
    Qt6::Network)
add_test(NAME ctr2max_stock_firmware_test COMMAND ctr2max_stock_firmware_test)

# One AetherSDR at a time on a CTR2's USB HID interface (Ctr2DeviceLock):
# another process is refused, this one may overlap its own holders, and a
# dead process's lock is taken over. The other process is the test itself.
add_executable(ctr2_device_lock_test tests/ctr2_device_lock_test.cpp)
target_include_directories(ctr2_device_lock_test PRIVATE src)
target_link_libraries(ctr2_device_lock_test PRIVATE aethercore Qt6::Core)
add_test(NAME ctr2_device_lock_test COMMAND ctr2_device_lock_test)

# Ctr2MaxRegistration (read-only littlefs) against synthetic stock-firmware
# volumes: registered (v1.02.00m's hashed Reg.txt), an earlier plain-text
# call (not taken), not registered, and no volume.
add_executable(ctr2max_registration_test tests/ctr2max_registration_test.cpp)
target_include_directories(ctr2max_registration_test PRIVATE src tests)
target_link_libraries(ctr2max_registration_test PRIVATE aethercore Qt6::Core)
add_test(NAME ctr2max_registration_test COMMAND ctr2max_registration_test)

# EspFirmwareCatalog and EspFirmwareDownloader over file:// URLs: only a
# manifest signed by a trusted Ed25519 key, with intact images, is accepted.
add_executable(esp_firmware_catalog_test tests/esp_firmware_catalog_test.cpp)
target_include_directories(esp_firmware_catalog_test PRIVATE src)
target_link_libraries(esp_firmware_catalog_test PRIVATE aethercore aether_monocypher Qt6::Core
    Qt6::Network)
add_test(NAME esp_firmware_catalog_test COMMAND esp_firmware_catalog_test)

# PropForecastClient over file:// URLs with injected clocks (no network):
# HamQSL at most hourly, NOAA every refresh, each source keeps its last good
# values, failures that never reached HamQSL re-arm, GOES X-ray first.
add_executable(prop_forecast_client_test tests/prop_forecast_client_test.cpp)
target_include_directories(prop_forecast_client_test PRIVATE src)
target_link_libraries(prop_forecast_client_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME prop_forecast_client_test COMMAND prop_forecast_client_test)

# HF Propagation Dashboard fed by that client (FetchOnOpen::No, so no network):
# precise refresh at kDetailRefreshMs, no zero tables without a forecast, last
# good NOAA values kept, omitted HamQSL fields shown as the placeholder.
add_executable(prop_dashboard_refresh_test
    tests/prop_dashboard_refresh_test.cpp
    src/gui/PropDashboardDialog.cpp
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(prop_dashboard_refresh_test PRIVATE src tests)
target_link_libraries(prop_dashboard_refresh_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network)
set_target_properties(prop_dashboard_refresh_test PROPERTIES AUTOMOC ON)
add_test(NAME prop_dashboard_refresh_test COMMAND prop_dashboard_refresh_test)
set_tests_properties(prop_dashboard_refresh_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# CTR2 HID I/O thread with injected device operations (no hidapi, no device,
# no sockets): shutdown never blocks the owner on slow writes, discardQueued()
# fences queued output and late acknowledgements, reads and failures surface.
add_executable(ctr2_hid_thread_port_test tests/ctr2_hid_thread_port_test.cpp)
target_include_directories(ctr2_hid_thread_port_test PRIVATE src)
target_link_libraries(ctr2_hid_thread_port_test PRIVATE aethercore Qt6::Core)
add_test(NAME ctr2_hid_thread_port_test COMMAND ctr2_hid_thread_port_test)

# Our TcpByteProxy server is the subject. Binds 127.0.0.1 ephemeral TCP ports
# (proxy listener + a generic byte peer standing in for the upstream); no radio
# protocol or firmware stand-in. Exit 77 when loopback cannot be bound.
add_executable(tcp_byte_proxy_test tests/tcp_byte_proxy_test.cpp)
target_include_directories(tcp_byte_proxy_test PRIVATE src)
target_link_libraries(tcp_byte_proxy_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME tcp_byte_proxy_test COMMAND tcp_byte_proxy_test)
set_tests_properties(tcp_byte_proxy_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)

# The AetherKnob audio spectrum: real FFT data through the feeder's band
# mapping; a tone must light the bar whose log band holds it.
add_executable(ctr2_audio_spectrum_feeder_test
    tests/ctr2_audio_spectrum_feeder_test.cpp
    src/gui/Ctr2AudioSpectrumFeeder.cpp
    src/gui/ClientEqFftAnalyzer.cpp)
target_include_directories(ctr2_audio_spectrum_feeder_test PRIVATE src)
target_link_libraries(ctr2_audio_spectrum_feeder_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME ctr2_audio_spectrum_feeder_test COMMAND ctr2_audio_spectrum_feeder_test)

# Our Ctr2UsbRelay link state machine is the subject. The HID port is an
# injected fake (no device). Binds 127.0.0.1 ephemeral TCP (a generic byte peer
# standing in for the radio endpoint), the relay's own ephemeral UDP socket on
# the radio-facing loopback address, and loopback UDP peers on 127.0.0.1 and
# 127.0.0.2. No radio protocol or firmware stand-in. Exit 77 when loopback
# cannot be bound.
add_executable(ctr2_usb_relay_test tests/ctr2_usb_relay_test.cpp)
target_include_directories(ctr2_usb_relay_test PRIVATE src)
target_link_libraries(ctr2_usb_relay_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME ctr2_usb_relay_test COMMAND ctr2_usb_relay_test)
set_tests_properties(ctr2_usb_relay_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)

# TCI over the CTR2 USB link (RFC #7720): TciReady framing, the TCI session,
# its bounds and the restart rule. Socket-free: a fake TciLocalClient stands
# in for AetherSDR's own TCI server, and the Flex socket never connects.
add_executable(ctr2_usb_tci_test tests/ctr2_usb_tci_test.cpp)
target_include_directories(ctr2_usb_tci_test PRIVATE src)
target_link_libraries(ctr2_usb_tci_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME ctr2_usb_tci_test COMMAND ctr2_usb_tci_test)
set_tests_properties(ctr2_usb_tci_test PROPERTIES TIMEOUT 60)

# Socket-free Stage-3 resource/service proof: revision stability, atomic
# snapshot-to-event sequencing, multi-client delivery, unsubscribe,
# coalescing/resync under pressure, normalized backend reconnect reclaim,
# external receive-audio AGC/squelch republish, stale-vs-live slice removal, and
# SimBackend -> RadioModel -> protocol.
add_executable(control_resource_service_test
    tests/control_resource_service_test.cpp
)
target_include_directories(control_resource_service_test PRIVATE src)
target_link_libraries(control_resource_service_test PRIVATE
    aethercore Qt6::Core)
add_test(NAME control_resource_service_test COMMAND control_resource_service_test)

# Socket-free catalogue/protocol tests: injected normalized discovery signals,
# plus the native RadioInfo -> DiscoveredRadio projection table-tested per family.
# QtNetwork is used only for QHostAddress validation, never a socket or peer.
add_executable(radio_catalogue_test
    src/core/control/RadioConnectionTarget.h
    tests/radio_catalogue_test.cpp
    src/core/discovery/RadioDiscoverySource.h
    src/core/control/RadioCatalogue.cpp
    src/core/control/ControlResourceStore.cpp
    $<TARGET_OBJECTS:aether_test_control_session>
    src/core/control/ControlCredentials.cpp
    $<TARGET_OBJECTS:aether_test_control_service>
    src/core/control/ControlPairing.cpp
    src/core/control/ControlProtocolCodec.cpp
)
target_include_directories(radio_catalogue_test PRIVATE src)
target_compile_definitions(radio_catalogue_test PRIVATE AETHERSDR_VERSION="${PROJECT_VERSION}")
target_link_libraries(radio_catalogue_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME radio_catalogue_test COMMAND radio_catalogue_test)

# Socket-free control proof: normalized discovery and connection target are
# injected; no radio backend, socket, settings store, or fake firmware peer.
add_executable(control_connection_test
    tests/control_connection_test.cpp
    src/core/control/RadioConnectionTarget.h
    src/core/discovery/RadioDiscoverySource.h
    src/core/control/RadioCatalogue.cpp
    src/core/control/ControlResourceStore.cpp
    $<TARGET_OBJECTS:aether_test_control_session>
    src/core/control/ControlCredentials.cpp
    $<TARGET_OBJECTS:aether_test_control_service>
    src/core/control/ControlPairing.cpp
    src/core/control/ControlProtocolCodec.cpp
)
target_include_directories(control_connection_test PRIVATE src)
target_compile_definitions(control_connection_test PRIVATE AETHERSDR_VERSION="${PROJECT_VERSION}")
target_link_libraries(control_connection_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME control_connection_test COMMAND control_connection_test)

# Each lightweight service fixture includes the same socket-free TX dispatch
# kernel, without linking the production model/backend or opening transports.
foreach(control_fixture control_authorization_test control_transport_lifecycle_test
                        radio_catalogue_test control_connection_test)
    target_sources(${control_fixture} PRIVATE
        src/core/control/TransmitControlTarget.h
        $<TARGET_OBJECTS:aether_test_transmit_control_service>)
endforeach()
foreach(control_fixture control_authorization_test radio_catalogue_test control_connection_test)
    target_sources(${control_fixture} PRIVATE src/core/TxCoordinator.cpp src/core/TxGrantManager.cpp)
endforeach()

# #5594 (M1): backends announce capability revisions. Socket-free — FlexBackend's
# radio-status decode is driven directly, and the RTL case asserts the opposite
# claim (a declaration that is fixed per session emits nothing).
add_executable(backend_capability_revision_test tests/backend_capability_revision_test.cpp)
target_include_directories(backend_capability_revision_test PRIVATE src tests)
target_link_libraries(backend_capability_revision_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME backend_capability_revision_test COMMAND backend_capability_revision_test)

# Shared MAIN/SUB backend with injected CI-V and PCM; no sockets or radio.
add_executable(icom_dual_receiver_test tests/icom_dual_receiver_test.cpp)
target_include_directories(icom_dual_receiver_test PRIVATE src tests)
target_link_libraries(icom_dual_receiver_test PRIVATE aethercore Qt6::Core)
add_test(NAME icom_dual_receiver_test COMMAND icom_dual_receiver_test)

# #7370: Icom native DPD (CI-V 16 67) codec, backend state machine, and TxApplet UI.
add_executable(icom_dpd_test
    tests/icom_dpd_test.cpp
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_tx_applet>
    $<TARGET_OBJECTS:aether_test_atu_pre_tune_dialog>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    src/gui/GlassGround.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
)
target_include_directories(icom_dpd_test PRIVATE src tests)
target_link_libraries(icom_dpd_test PRIVATE aethercore Qt6::Core Qt6::Widgets Qt6::Test)
set_target_properties(icom_dpd_test PROPERTIES AUTOMOC ON)
add_test(NAME icom_dpd_test COMMAND icom_dpd_test)
set_tests_properties(icom_dpd_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# #5347: injected Icom model profiles, no session/transport/device.
add_executable(icom_panadapter_capacity_test tests/icom_panadapter_capacity_test.cpp)
target_include_directories(icom_panadapter_capacity_test PRIVATE src tests)
target_link_libraries(icom_panadapter_capacity_test PRIVATE aethercore Qt6::Core)
add_test(NAME icom_panadapter_capacity_test COMMAND icom_panadapter_capacity_test)

# #5890: bounded concrete-backend receive contracts. No bound socket, fake
# firmware peer or hardware connection; Demo uses its own synthetic source.
add_executable(backend_receive_contract_test tests/backend_receive_contract_test.cpp)
target_include_directories(backend_receive_contract_test PRIVATE src tests)
target_link_libraries(backend_receive_contract_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME backend_receive_contract_test COMMAND backend_receive_contract_test)

# #5904: production receive bindings, injected observations/dispatch only.
# No bound socket, firmware peer, hardware, DSP worker or TX operation.
add_executable(receive_intent_routing_test tests/receive_intent_routing_test.cpp)
target_include_directories(receive_intent_routing_test PRIVATE src tests)
target_link_libraries(receive_intent_routing_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME receive_intent_routing_test COMMAND receive_intent_routing_test)

# #6506: injected status, command sinks, entitlement and calibration lifetimes.
add_executable(auto_agc_threshold_test tests/auto_agc_threshold_test.cpp)
target_include_directories(auto_agc_threshold_test PRIVATE src tests)
target_link_libraries(auto_agc_threshold_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME auto_agc_threshold_test COMMAND auto_agc_threshold_test)

# ATU start on the IRadioBackend seam passes the TX gate (#5558): injected
# backend records setAtu(); no sockets, no radio.
add_executable(atu_seam_gate_test tests/atu_seam_gate_test.cpp)
target_include_directories(atu_seam_gate_test PRIVATE src tests)
target_link_libraries(atu_seam_gate_test PRIVATE aethercore Qt6::Core)
add_test(NAME atu_seam_gate_test COMMAND atu_seam_gate_test)

# #5637 §1: explicit dispatch/local-only receipts suppress commandDropped;
# unsupported controls still report refusal regardless of advertised capability.
# Injected backend records the seam calls; no sockets, no radio.
add_executable(transmit_seam_drop_notice_test tests/transmit_seam_drop_notice_test.cpp)
target_include_directories(transmit_seam_drop_notice_test PRIVATE src tests)
target_link_libraries(transmit_seam_drop_notice_test PRIVATE aethercore Qt6::Core)
add_test(NAME transmit_seam_drop_notice_test COMMAND transmit_seam_drop_notice_test)

# Socket-free model intent routing, stale/lifetime guards and Flex encoding.
add_executable(model_control_routing_test tests/model_control_routing_test.cpp)
target_include_directories(model_control_routing_test PRIVATE src tests)
target_link_libraries(model_control_routing_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME model_control_routing_test COMMAND model_control_routing_test)

# #5443: use cold backend signals to exercise pan lookup and slot reuse.
add_executable(radiomodel_pan_id_mapping_test tests/radiomodel_pan_id_mapping_test.cpp)
target_include_directories(radiomodel_pan_id_mapping_test PRIVATE src tests)
target_link_libraries(radiomodel_pan_id_mapping_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME radiomodel_pan_id_mapping_test COMMAND radiomodel_pan_id_mapping_test)

# Production encoders, model sequencing and in-memory transport injection;
# no listener, bind, connect or synthetic firmware peer.
add_executable(session_control_test tests/session_control_test.cpp)
target_include_directories(session_control_test PRIVATE src tests)
target_link_libraries(session_control_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(session_control_test PROPERTIES AUTOMOC ON)
add_test(NAME session_control_test COMMAND session_control_test)
set_tests_properties(session_control_test PROPERTIES TIMEOUT 45)

add_executable(radio_setup_control_routing_test tests/radio_setup_control_routing_test.cpp)
add_executable(radio_administration_control_test tests/radio_administration_control_test.cpp)
target_include_directories(radio_administration_control_test PRIVATE src tests)
target_link_libraries(radio_administration_control_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME radio_administration_control_test COMMAND radio_administration_control_test)
set_tests_properties(radio_administration_control_test PROPERTIES TIMEOUT 45)
target_include_directories(radio_setup_control_routing_test PRIVATE src tests)
target_link_libraries(radio_setup_control_routing_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME radio_setup_control_routing_test COMMAND radio_setup_control_routing_test)
set_tests_properties(radio_setup_control_routing_test PROPERTIES TIMEOUT 45)

# Socket-free bookmark/CAT routing through production handlers and encoders.
add_executable(bandstack_cat_controls_test tests/bandstack_cat_controls_test.cpp)
target_include_directories(bandstack_cat_controls_test PRIVATE src tests)
target_link_libraries(bandstack_cat_controls_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME bandstack_cat_controls_test COMMAND bandstack_cat_controls_test)
set_tests_properties(bandstack_cat_controls_test PROPERTIES TIMEOUT 30)

# #6614: injected production writers and an unbound automation server object.
# No socket endpoint, synthetic firmware peer, physical device or TX operation.
add_executable(desktop_utility_routing_test tests/desktop_utility_routing_test.cpp)
target_include_directories(desktop_utility_routing_test PRIVATE src tests)
target_link_libraries(desktop_utility_routing_test PRIVATE aetherdesktop_support aethercore Qt6::Core Qt6::Widgets Qt6::Test)
add_test(NAME desktop_utility_routing_test COMMAND desktop_utility_routing_test)
set_tests_properties(desktop_utility_routing_test PROPERTIES TIMEOUT 30
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;AETHER_AUTOMATION_NO_TX=1")

# Socket-free frequency control: a recording engine backend and normalized
# observations exercise the production target/service. LocalControlServer
# instances only test startup binding; neither listens or opens an endpoint.
add_executable(control_slice_frequency_test tests/control_slice_frequency_test.cpp)
target_include_directories(control_slice_frequency_test PRIVATE src tests)
target_link_libraries(control_slice_frequency_test PRIVATE aethercore Qt6::Core)
add_test(NAME control_slice_frequency_test COMMAND control_slice_frequency_test)

# Socket-free typed receive admission; injected backend intents and separate
# normalized observations, no synthetic firmware peer or network endpoint.
add_executable(control_receive_test tests/control_receive_test.cpp)
target_include_directories(control_receive_test PRIVATE src tests)
target_link_libraries(control_receive_test PRIVATE aethercore Qt6::Core)
add_test(NAME control_receive_test COMMAND control_receive_test)

# Socket-free length check for the local control endpoint path (sun_path). On
# Linux it also calls LocalControlServer::listen() on an over-long path, which
# is refused before the lock or any bind; no socket is opened.
add_executable(local_socket_path_test tests/local_socket_path_test.cpp)
target_include_directories(local_socket_path_test PRIVATE src)
target_link_libraries(local_socket_path_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME local_socket_path_test COMMAND local_socket_path_test)

# Socket-free bounded telemetry and transmit observation. The test injects
# samples and a monotonic clock, with no sockets, peers, timers waited on or TX.
add_executable(control_telemetry_test tests/control_telemetry_test.cpp)
target_include_directories(control_telemetry_test PRIVATE src tests)
target_link_libraries(control_telemetry_test PRIVATE aethercore Qt6::Core)
add_test(NAME control_telemetry_test COMMAND control_telemetry_test)

# Socket-free frontEndOverload resource: offered only to a backend declaring
# frontEndOverloadObservation, withdrawn on disconnect, and the per-family
# declarations read from the production backends.
add_executable(control_front_end_overload_test tests/control_front_end_overload_test.cpp)
target_include_directories(control_front_end_overload_test PRIVATE src tests)
target_link_libraries(control_front_end_overload_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME control_front_end_overload_test COMMAND control_front_end_overload_test)

# not registered: explicit opt-in diagnostic. Launches OUR aetherd and binds
# its unique QLocalServer endpoint (Unix-domain socket / Windows named pipe).
# Built-in Demo only; no third-party firmware peer. Exit 77 on listen refusal.
# Never part of the default build, CTest graph or per-PR CI gate.
add_executable(aetherd_receive_smoke EXCLUDE_FROM_ALL tools/aetherd_receive_smoke.cpp)
target_link_libraries(aetherd_receive_smoke PRIVATE Qt6::Core Qt6::Network)

# Real factory wiring, with local=false: simulator metadata only, no sockets,
# device scans, radio connections or third-party firmware stand-ins.
add_executable(radio_discovery_source_test tests/radio_discovery_source_test.cpp)
target_include_directories(radio_discovery_source_test PRIVATE src)
target_link_libraries(radio_discovery_source_test PRIVATE aethercore Qt6::Core)
add_test(NAME radio_discovery_source_test COMMAND radio_discovery_source_test)

# Socket-free daemon startup policy: a fresh child process reads isolated saved
# nicknames through native static helpers; no discovery source is started with
# local=true and no socket, USB scan or synthetic firmware peer is used.
# Also checks directed-address diagnostics with an invalid logical endpoint
# guarding every child: no bind occurs even if argument validation regresses.
add_executable(aetherd_discovery_startup_test tests/aetherd_discovery_startup_test.cpp)
target_include_directories(aetherd_discovery_startup_test PRIVATE src tests)
target_compile_definitions(aetherd_discovery_startup_test PRIVATE AETHERSDR_VERSION="${PROJECT_VERSION}")
target_link_libraries(aetherd_discovery_startup_test PRIVATE aethercore Qt6::Core)
add_dependencies(aetherd_discovery_startup_test aetherd)
add_test(NAME aetherd_discovery_startup_test
    COMMAND aetherd_discovery_startup_test $<TARGET_FILE:aetherd>)

# A stop must finish normal teardown and release the radio before escalation.
add_executable(aetherd_graceful_stop_test tests/aetherd_graceful_stop_test.cpp
    src/aetherd/GracefulStop.cpp)
target_include_directories(aetherd_graceful_stop_test PRIVATE src tests)
target_link_libraries(aetherd_graceful_stop_test PRIVATE aethercore Qt6::Core)
if(WIN32)
    # Socket-free. Only the test process receives a break in its private console.
    add_test(NAME aetherd_graceful_stop_test COMMAND aetherd_graceful_stop_test)
else()
    # Socket: runs the real aetherd, which listens on the QLocalServer endpoint
    # graceful-stop-test-<pid>; a refused listen fails the case in about 1.5 s.
    add_dependencies(aetherd_graceful_stop_test aetherd)
    add_test(NAME aetherd_graceful_stop_test
        COMMAND aetherd_graceful_stop_test $<TARGET_FILE:aetherd>)
endif()

# Async bridge-start outcome policy (#4181): socket-free, the bind result is
# injected as a bool — see AutomationBridgeSettings::recordStartOutcome().
add_executable(automation_bridge_start_outcome_test tests/automation_bridge_start_outcome_test.cpp)
target_include_directories(automation_bridge_start_outcome_test PRIVATE src tests)
target_link_libraries(automation_bridge_start_outcome_test PRIVATE aethercore Qt6::Core)
add_test(NAME automation_bridge_start_outcome_test COMMAND automation_bridge_start_outcome_test)

# ── Digital-voice / D-STAR tests ─────────────────────────────────────────────
# Guarded by the same condition as the aether-dv-waveform target they exercise.
# DIGITAL_VOICE_WAVEFORM_DIR, CRDV_DIR and crdv::crdv are all defined by the time
# the root file reaches its include() of this one.
if((UNIX OR WIN32) AND ENABLE_DSTAR)
    add_test(NAME aether_dv_waveform_no_args
        COMMAND ${CMAKE_COMMAND}
            -DHELPER=$<TARGET_FILE:aether-dv-waveform>
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_digital_voice_waveform_no_args.cmake
    )

    # These targets opt IN to ASan+UBSan locally, so a developer running them
    # by hand gets the checks without configuring anything.
    #
    # STAND DOWN when the build is already being compiled under a sanitizer of
    # its own. ASan and TSan are mutually exclusive — `cc1plus: error:
    # '-fsanitize=thread' is incompatible with '-fsanitize=address'` — so
    # adding ASan unconditionally here breaks the TSan CI job at COMPILE time,
    # and it breaks it for the whole repo, not just these 13 targets: the job
    # never gets far enough to run anything. That is what took thread-sanitizer
    # coverage to zero for ten consecutive weekly runs (issue #4360).
    #
    # Keyed off the flags actually arriving from the environment, but matched
    # against a DELIBERATELY NARROW list of sanitizer names — see the last
    # paragraph for why it cannot be "any sanitizer". The list is thread,
    # memory and hwaddress: the three that cannot coexist with address. A new
    # sanitizer that also conflicts has to be added here; the alternation is
    # the whole contract, so keep it and the message below in step.
    #
    # BOTH language flags are checked. Most of these targets are C, but Qt's
    # AUTOMOC generates a C++ TU (mocs_compilation.cpp) for each of them —
    # CMAKE_AUTOMOC is ON globally — and that generated file is the one CI
    # actually dies on, compiled by c++ with CMAKE_CXX_FLAGS. Today's workflow
    # sets only CXXFLAGS, so CXX alone would be enough; checking CFLAGS too
    # means a job that sets only CFLAGS does not quietly reintroduce this.
    #
    # ONLY A CONFLICTING SANITIZER DISARMS THIS, not any sanitizer at all.
    # The distinction is load-bearing and the naive test gets it backwards:
    # sanitizers.yml sets CXXFLAGS but never CFLAGS, so on the ASAN job a
    # blanket "an external sanitizer is present" test would stand this opt-in
    # down and nothing would replace it for the C sources — the .c files would
    # silently lose the ASan coverage this helper exists to give them, in the
    # one job that currently reports real results. ASan+UBSan arriving from the
    # environment is what we add anyway, so there is nothing to stand down for;
    # only a sanitizer that cannot coexist with address (thread, memory,
    # hwaddress) forces the retreat.
    #
    # `[a-z,]*` matches neither `-` nor `=` nor space, which is what keeps the
    # alternation from over-reaching: `-fno-sanitize=thread` has no
    # `-fsanitize=` substring, `-fsanitize=kernel-address` stops at the hyphen,
    # and `-fsanitize=address` does not contain `hwaddress`. Reordered lists
    # (`-fsanitize=undefined,thread`) still match.
    #
    # THREE sources are scanned, because a sanitizer can arrive three ways and
    # this guard is only as good as its narrowest blind spot:
    #   - CMAKE_CXX_FLAGS and CMAKE_C_FLAGS, which is how sanitizers.yml
    #     delivers them (CXXFLAGS/CFLAGS in the job environment);
    #   - AETHERSDR_SANITIZER, the tree-wide option (CMakeLists.txt). It
    #     reaches targets through add_compile_options and therefore NEVER
    #     appears in the FLAGS variables, so scanning only those two is blind
    #     to it. That blindness re-creates #4360 exactly, and not in theory:
    #     configuring -DAETHERSDR_SANITIZER=thread with the two-source form
    #     produced translation units carrying both -fsanitize=thread and
    #     -fsanitize=address,undefined, and this message did not print. It was
    #     77 of them when measured (Debug, Linux/GCC, ENABLE_DSTAR on, at
    #     #5419); the figure tracks the target list below and will drift, so
    #     treat it as scale rather than as a number to assert on.
    # When the option is "none" the synthesized string is "-fsanitize=none",
    # which matches nothing in the alternation.
    set(_aether_dv_external_sanitizer OFF)
    foreach(_aether_dv_flags
            "${CMAKE_CXX_FLAGS}" "${CMAKE_C_FLAGS}" "-fsanitize=${AETHERSDR_SANITIZER}")
        if(_aether_dv_flags MATCHES "-fsanitize=[a-z,]*(thread|memory|hwaddress)")
            set(_aether_dv_external_sanitizer ON)
        endif()
    endforeach()
    if(_aether_dv_external_sanitizer)
        message(STATUS
            "Digital-voice tests: a conflicting sanitizer "
            "(thread/memory/hwaddress) is in the C/CXX flags — not adding "
            "ASan+UBSan, they cannot coexist")
    endif()
    # Cached so the function does not depend on its caller's scope: today every
    # call site is in this file, but a function reading a plain variable set
    # elsewhere would silently re-arm if it were ever called from another
    # directory scope.
    set(AETHER_DV_EXTERNAL_SANITIZER "${_aether_dv_external_sanitizer}"
        CACHE INTERNAL "A conflicting sanitizer arrived in CMAKE_{C,CXX}_FLAGS")

    function(aether_enable_digital_voice_test_sanitizers target)
        if(AETHER_DV_EXTERNAL_SANITIZER)
            return()
        endif()
        if(NOT WIN32 AND CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
            target_compile_options(${target} PRIVATE
                -fsanitize=address,undefined
                -fno-omit-frame-pointer)
            target_link_options(${target} PRIVATE -fsanitize=address,undefined)
        endif()
    endfunction()

    add_executable(crdv_cleanroom_test
        third_party/crdv/tests/test_main.c)
    target_link_libraries(crdv_cleanroom_test PRIVATE crdv::crdv)
    aether_enable_digital_voice_test_sanitizers(crdv_cleanroom_test)
    add_test(NAME crdv_cleanroom_test COMMAND crdv_cleanroom_test)
    add_test(NAME crdv_manifest_test
        COMMAND ${CMAKE_COMMAND}
            -DCRDV_DIR=${CRDV_DIR}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/verify_crdv_manifest.cmake)

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # Wrap D2XX transport calls without opening a serial device.
        add_executable(thumbdv_init_reply_test
            tests/thumbdv_init_reply_test.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV/thumbDV.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/aether_serial_compat.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/hal_buffer.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/utils.c)
        target_compile_definitions(thumbdv_init_reply_test PRIVATE
            _DEFAULT_SOURCE AETHER_DSTAR_TESTING)
        target_include_directories(thumbdv_init_reply_test BEFORE PRIVATE
            ${DIGITAL_VOICE_WAVEFORM_DIR}/compat
            ${DIGITAL_VOICE_WAVEFORM_DIR}/include
            ${DIGITAL_VOICE_WAVEFORM_DIR}
            ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface)
        target_link_libraries(thumbdv_init_reply_test PRIVATE Threads::Threads)
        target_link_options(thumbdv_init_reply_test PRIVATE
            LINKER:--wrap=FT_GetStatus LINKER:--wrap=FT_Read LINKER:--wrap=FT_Write)
        aether_enable_digital_voice_test_sanitizers(thumbdv_init_reply_test)
        add_test(NAME thumbdv_init_reply_test COMMAND thumbdv_init_reply_test)
    endif()

    add_executable(digital_voice_protocol_test
        tests/digital_voice_protocol_test.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_ipv4_source_filter.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_smartsdr_command.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_tcp_frame_buffer.c)
    target_include_directories(digital_voice_protocol_test BEFORE PRIVATE
        $<$<BOOL:${WIN32}>:${DIGITAL_VOICE_WAVEFORM_DIR}/compat/windows>
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface)
    if(WIN32)
        target_link_libraries(digital_voice_protocol_test PRIVATE ws2_32)
    endif()
    aether_enable_digital_voice_test_sanitizers(digital_voice_protocol_test)
    add_test(NAME digital_voice_protocol_test COMMAND digital_voice_protocol_test)

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # Exercise the real helper entry point with transport startup replaced.
        add_executable(dstar_helper_shutdown_test
            tests/dstar_helper_shutdown_test.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/main.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_smartsdr_command.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_tcp_frame_buffer.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/smartsdr_dsp_api.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/traffic_cop.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/utils.c)
        target_compile_definitions(dstar_helper_shutdown_test PRIVATE _DEFAULT_SOURCE)
        target_include_directories(dstar_helper_shutdown_test BEFORE PRIVATE
            ${DIGITAL_VOICE_WAVEFORM_DIR}/compat
            ${DIGITAL_VOICE_WAVEFORM_DIR}/include
            ${DIGITAL_VOICE_WAVEFORM_DIR}
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface
            ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV
            ${CMAKE_SOURCE_DIR}/third_party/crdv/include)
        target_link_libraries(dstar_helper_shutdown_test PRIVATE Threads::Threads)
        target_link_options(dstar_helper_shutdown_test PRIVATE
            LINKER:--wrap=tc_Init LINKER:--wrap=pause LINKER:--wrap=sigwait)
        aether_enable_digital_voice_test_sanitizers(dstar_helper_shutdown_test)
        set(DSTAR_SHUTDOWN_ARGS --host 127.0.0.1 --mode DSTR --underlying-mode DFM
            --waveform-name AetherDStar --mycall N0CALL)
        add_test(NAME dstar_helper_shutdown_test COMMAND dstar_helper_shutdown_test
            ${DSTAR_SHUTDOWN_ARGS})
        add_test(NAME dstar_helper_shutdown_pending_signal_test COMMAND dstar_helper_shutdown_test
            ${DSTAR_SHUTDOWN_ARGS})
        set_tests_properties(dstar_helper_shutdown_test dstar_helper_shutdown_pending_signal_test
            PROPERTIES TIMEOUT 4)
        set_tests_properties(dstar_helper_shutdown_pending_signal_test
            PROPERTIES ENVIRONMENT "DSTAR_TEST_SIGNAL_DURING_STARTUP=1")
    endif()

    add_executable(digital_voice_buffer_queue_test
        tests/digital_voice_buffer_queue_test.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_buffer_queue.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/hal_buffer.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/utils.c)
    target_compile_definitions(digital_voice_buffer_queue_test PRIVATE _DEFAULT_SOURCE)
    target_include_directories(digital_voice_buffer_queue_test BEFORE PRIVATE
        $<$<BOOL:${WIN32}>:${DIGITAL_VOICE_WAVEFORM_DIR}/compat/windows>
        ${DIGITAL_VOICE_WAVEFORM_DIR}/compat
        ${DIGITAL_VOICE_WAVEFORM_DIR}/include
        ${DIGITAL_VOICE_WAVEFORM_DIR}
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface)
    target_link_libraries(digital_voice_buffer_queue_test PRIVATE Threads::Threads)
    if(NOT WIN32)
        target_link_libraries(digital_voice_buffer_queue_test PRIVATE m)
    endif()
    aether_enable_digital_voice_test_sanitizers(digital_voice_buffer_queue_test)
    add_test(NAME digital_voice_buffer_queue_test COMMAND digital_voice_buffer_queue_test)

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # Wrap D2XX reads without opening a serial device.
        add_executable(thumbdv_media_reply_test
            tests/thumbdv_media_reply_test.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV/thumbDV.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/aether_serial_compat.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/hal_buffer.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/utils.c)
        target_compile_definitions(thumbdv_media_reply_test PRIVATE
            _DEFAULT_SOURCE AETHER_DSTAR_TESTING)
        target_include_directories(thumbdv_media_reply_test BEFORE PRIVATE
            ${DIGITAL_VOICE_WAVEFORM_DIR}/compat
            ${DIGITAL_VOICE_WAVEFORM_DIR}/include
            ${DIGITAL_VOICE_WAVEFORM_DIR}
            ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface)
        target_link_libraries(thumbdv_media_reply_test PRIVATE Threads::Threads)
        target_link_options(thumbdv_media_reply_test PRIVATE
            LINKER:--wrap=FT_GetStatus LINKER:--wrap=FT_Read)
        aether_enable_digital_voice_test_sanitizers(thumbdv_media_reply_test)
        add_test(NAME thumbdv_media_reply_test COMMAND thumbdv_media_reply_test)
    endif()

    add_executable(digital_voice_slice_ownership_test
        tests/digital_voice_slice_ownership_test.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/digital_voice_slice_ownership.c)
    target_include_directories(digital_voice_slice_ownership_test PRIVATE
        ${DIGITAL_VOICE_WAVEFORM_DIR}/include
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface)
    aether_enable_digital_voice_test_sanitizers(digital_voice_slice_ownership_test)
    add_test(NAME digital_voice_slice_ownership_test
        COMMAND digital_voice_slice_ownership_test)

    add_executable(dstar_modem_test
        tests/dstar_modem_test.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_dstar_protocol.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_smartsdr_command.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/utils.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV/gmsk_modem.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/circular_buffer.c
    )
    target_compile_definitions(dstar_modem_test PRIVATE _DEFAULT_SOURCE)
    target_include_directories(dstar_modem_test BEFORE PRIVATE
        $<$<BOOL:${WIN32}>:${DIGITAL_VOICE_WAVEFORM_DIR}/compat/windows>
        ${DIGITAL_VOICE_WAVEFORM_DIR}/compat
        ${DIGITAL_VOICE_WAVEFORM_DIR}/include
        ${DIGITAL_VOICE_WAVEFORM_DIR}
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface
        ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV
        ${CMAKE_SOURCE_DIR}/third_party/crdv/include)
    target_link_libraries(dstar_modem_test PRIVATE Threads::Threads crdv::crdv)
    if(NOT WIN32)
        target_link_libraries(dstar_modem_test PRIVATE m)
    endif()
    aether_enable_digital_voice_test_sanitizers(dstar_modem_test)
    add_test(NAME dstar_modem_test COMMAND dstar_modem_test)

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # Exercise serial request admission with injected D2XX I/O and read wakes.
        add_executable(thumbdv_request_order_test
            tests/thumbdv_request_order_test.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV/thumbDV.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/aether_serial_compat.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/hal_buffer.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/utils.c)
        target_compile_definitions(thumbdv_request_order_test PRIVATE
            _DEFAULT_SOURCE AETHER_DSTAR_TESTING)
        target_include_directories(thumbdv_request_order_test BEFORE PRIVATE
            ${DIGITAL_VOICE_WAVEFORM_DIR}/compat
            ${DIGITAL_VOICE_WAVEFORM_DIR}/include
            ${DIGITAL_VOICE_WAVEFORM_DIR}
            ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface)
        target_link_libraries(thumbdv_request_order_test PRIVATE Threads::Threads)
        target_link_options(thumbdv_request_order_test PRIVATE
            LINKER:--wrap=FT_GetStatus LINKER:--wrap=FT_Read
            LINKER:--wrap=FT_Write LINKER:--wrap=sem_post)
        aether_enable_digital_voice_test_sanitizers(thumbdv_request_order_test)
        add_test(NAME thumbdv_request_order_test COMMAND thumbdv_request_order_test)
    endif()

    add_executable(dstar_transmit_state_test
        tests/dstar_transmit_state_test.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/dstar_transmit_state.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/dstar_tx_output.c)
    target_include_directories(dstar_transmit_state_test BEFORE PRIVATE
        $<$<BOOL:${WIN32}>:${DIGITAL_VOICE_WAVEFORM_DIR}/compat/windows>
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface)
    target_link_libraries(dstar_transmit_state_test PRIVATE Threads::Threads)
    if(NOT WIN32)
        target_link_libraries(dstar_transmit_state_test PRIVATE m)
    endif()
    aether_enable_digital_voice_test_sanitizers(dstar_transmit_state_test)
    add_test(NAME dstar_transmit_state_test COMMAND dstar_transmit_state_test)

    add_executable(digital_voice_tx_gate_test
        tests/digital_voice_tx_gate_test.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/digital_voice_tx_gate.c)
    target_include_directories(digital_voice_tx_gate_test PRIVATE
        ${DIGITAL_VOICE_WAVEFORM_DIR}/include
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface)
    aether_enable_digital_voice_test_sanitizers(digital_voice_tx_gate_test)
    add_test(NAME digital_voice_tx_gate_test COMMAND digital_voice_tx_gate_test)

    add_executable(vita_packet_admission_test
        tests/vita_packet_admission_test.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_vita_packet_validator.c)
    target_include_directories(vita_packet_admission_test PRIVATE
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface
        ${CMAKE_SOURCE_DIR}/third_party/crdv/include)
    target_link_libraries(vita_packet_admission_test PRIVATE crdv::crdv)
    aether_enable_digital_voice_test_sanitizers(vita_packet_admission_test)
    add_test(NAME vita_packet_admission_test COMMAND vita_packet_admission_test)

    add_executable(dstar_tx_path_test
        tests/dstar_tx_path_test.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_smartsdr_command.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_dstar_protocol.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/digital_voice_tx_gate.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/dstar_transmit_state.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/dstar_tx_stream.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/utils.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/vita_output.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV/gmsk_modem.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/circular_buffer.c)
    target_compile_features(dstar_tx_path_test PRIVATE c_std_11)
    target_compile_definitions(dstar_tx_path_test PRIVATE _DEFAULT_SOURCE)
    target_include_directories(dstar_tx_path_test BEFORE PRIVATE
        $<$<BOOL:${WIN32}>:${DIGITAL_VOICE_WAVEFORM_DIR}/compat/windows>
        ${DIGITAL_VOICE_WAVEFORM_DIR}/compat
        ${DIGITAL_VOICE_WAVEFORM_DIR}/include
        ${DIGITAL_VOICE_WAVEFORM_DIR}
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface
        ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV
        ${CMAKE_SOURCE_DIR}/third_party/crdv/include)
    target_link_libraries(dstar_tx_path_test PRIVATE Threads::Threads crdv::crdv)
    if(NOT WIN32)
        target_link_libraries(dstar_tx_path_test PRIVATE m)
    endif()
    if(WIN32)
        target_link_libraries(dstar_tx_path_test PRIVATE ws2_32)
    endif()
    aether_enable_digital_voice_test_sanitizers(dstar_tx_path_test)
    add_test(NAME dstar_tx_path_test COMMAND dstar_tx_path_test)

    add_executable(vita_packet_count_test
        tests/vita_packet_count_test.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/vita_packet_sequence.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/vita_output.c)
    target_compile_features(vita_packet_count_test PRIVATE c_std_11)
    target_compile_definitions(vita_packet_count_test PRIVATE _DEFAULT_SOURCE)
    target_include_directories(vita_packet_count_test BEFORE PRIVATE
        $<$<BOOL:${WIN32}>:${DIGITAL_VOICE_WAVEFORM_DIR}/compat/windows>
        ${DIGITAL_VOICE_WAVEFORM_DIR}/compat
        ${DIGITAL_VOICE_WAVEFORM_DIR}/include
        ${DIGITAL_VOICE_WAVEFORM_DIR}
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface)
    aether_enable_digital_voice_test_sanitizers(vita_packet_count_test)
    if(WIN32)
        target_link_libraries(vita_packet_count_test PRIVATE ws2_32)
    endif()
    add_test(NAME vita_packet_count_test COMMAND vita_packet_count_test)

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # Inject the serial reads and elapsed time without opening a device.
        add_executable(thumbdv_response_deadline_test
            tests/thumbdv_response_deadline_test.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/hal_buffer.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/utils.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV/thumbDV.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/aether_serial_compat.c)
        target_compile_definitions(thumbdv_response_deadline_test PRIVATE _DEFAULT_SOURCE)
        target_include_directories(thumbdv_response_deadline_test BEFORE PRIVATE
            ${DIGITAL_VOICE_WAVEFORM_DIR}/compat
            ${DIGITAL_VOICE_WAVEFORM_DIR}/include
            ${DIGITAL_VOICE_WAVEFORM_DIR}
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface
            ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV)
        target_link_libraries(thumbdv_response_deadline_test PRIVATE Threads::Threads)
        target_link_options(thumbdv_response_deadline_test PRIVATE
            LINKER:--wrap=clock_gettime LINKER:--wrap=usleep
            LINKER:--wrap=FT_GetStatus LINKER:--wrap=FT_Read)
        aether_enable_digital_voice_test_sanitizers(thumbdv_response_deadline_test)
        add_test(NAME thumbdv_response_deadline_test COMMAND thumbdv_response_deadline_test)
    endif()

    add_executable(dstar_waveform_metrics_test
        tests/dstar_waveform_metrics_test.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/dstar_waveform_metrics.c)
    target_include_directories(dstar_waveform_metrics_test PRIVATE
        ${DIGITAL_VOICE_WAVEFORM_DIR}/include
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface)
    if(NOT WIN32)
        target_link_libraries(dstar_waveform_metrics_test PRIVATE m)
    endif()
    aether_enable_digital_voice_test_sanitizers(dstar_waveform_metrics_test)
    add_test(NAME dstar_waveform_metrics_test COMMAND dstar_waveform_metrics_test)

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # Inject wait-state and transport outcomes without opening a socket.
        add_executable(digital_voice_command_admission_test
            tests/digital_voice_command_admission_test.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_smartsdr_command.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_tcp_frame_buffer.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/traffic_cop.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/utils.c)
        target_compile_definitions(digital_voice_command_admission_test PRIVATE _DEFAULT_SOURCE)
        target_include_directories(digital_voice_command_admission_test BEFORE PRIVATE
            ${DIGITAL_VOICE_WAVEFORM_DIR}/compat
            ${DIGITAL_VOICE_WAVEFORM_DIR}/include
            ${DIGITAL_VOICE_WAVEFORM_DIR}
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface)
        target_link_libraries(digital_voice_command_admission_test PRIVATE Threads::Threads)
        target_link_options(digital_voice_command_admission_test PRIVATE
            LINKER:--wrap=safe_malloc LINKER:--wrap=sem_init LINKER:--wrap=sem_destroy
            LINKER:--wrap=send)
        aether_enable_digital_voice_test_sanitizers(digital_voice_command_admission_test)
        add_test(NAME digital_voice_command_admission_test COMMAND digital_voice_command_admission_test)
    endif()

    add_executable(digital_voice_mode_registry_test
        tests/digital_voice_mode_registry_test.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_smartsdr_command.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/digital_voice_mode_registry.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/utils.c)
    target_compile_definitions(digital_voice_mode_registry_test PRIVATE _DEFAULT_SOURCE)
    target_include_directories(digital_voice_mode_registry_test BEFORE PRIVATE
        $<$<BOOL:${WIN32}>:${DIGITAL_VOICE_WAVEFORM_DIR}/compat/windows>
        ${DIGITAL_VOICE_WAVEFORM_DIR}/compat
        ${DIGITAL_VOICE_WAVEFORM_DIR}/include
        ${DIGITAL_VOICE_WAVEFORM_DIR}
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface
        ${CMAKE_SOURCE_DIR}/third_party/crdv/include)
    target_link_libraries(digital_voice_mode_registry_test PRIVATE
        Threads::Threads crdv::crdv)
    if(WIN32)
        target_link_libraries(digital_voice_mode_registry_test PRIVATE ws2_32)
    endif()
    aether_enable_digital_voice_test_sanitizers(digital_voice_mode_registry_test)
    add_test(NAME digital_voice_mode_registry_test COMMAND digital_voice_mode_registry_test)

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # Linker wrappers inject transport and time without opening a socket.
        add_executable(digital_voice_command_deadline_test
            tests/digital_voice_command_deadline_test.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_smartsdr_command.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_tcp_frame_buffer.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/traffic_cop.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/utils.c)
        target_compile_definitions(digital_voice_command_deadline_test PRIVATE _DEFAULT_SOURCE)
        target_include_directories(digital_voice_command_deadline_test BEFORE PRIVATE
            ${DIGITAL_VOICE_WAVEFORM_DIR}/compat
            ${DIGITAL_VOICE_WAVEFORM_DIR}/include
            ${DIGITAL_VOICE_WAVEFORM_DIR}
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface)
        target_link_libraries(digital_voice_command_deadline_test PRIVATE Threads::Threads)
        target_link_options(digital_voice_command_deadline_test PRIVATE
            LINKER:--wrap=clock_gettime LINKER:--wrap=time
            LINKER:--wrap=sem_timedwait LINKER:--wrap=send)
        aether_enable_digital_voice_test_sanitizers(digital_voice_command_deadline_test)
        add_test(NAME digital_voice_command_deadline_test COMMAND digital_voice_command_deadline_test)
    endif()

    if(UNIX)
        add_executable(thumbdv_serial_write_test tests/thumbdv_serial_write_test.c)
        target_compile_definitions(thumbdv_serial_write_test PRIVATE _DEFAULT_SOURCE)
        target_include_directories(thumbdv_serial_write_test PRIVATE
            ${DIGITAL_VOICE_WAVEFORM_DIR}
            ${DIGITAL_VOICE_WAVEFORM_DIR}/include)
        aether_enable_digital_voice_test_sanitizers(thumbdv_serial_write_test)
        add_test(NAME thumbdv_serial_write_test COMMAND thumbdv_serial_write_test)
    endif()

    add_executable(thumbdv_queue_test
        tests/thumbdv_queue_test.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/hal_buffer.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/utils.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV/thumbDV.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/aether_sem_compat.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/aether_serial_compat.c)
    target_compile_definitions(thumbdv_queue_test PRIVATE
        _DEFAULT_SOURCE
        AETHER_DSTAR_TESTING)
    target_include_directories(thumbdv_queue_test BEFORE PRIVATE
        $<$<BOOL:${WIN32}>:${DIGITAL_VOICE_WAVEFORM_DIR}/compat/windows>
        ${DIGITAL_VOICE_WAVEFORM_DIR}/compat
        ${DIGITAL_VOICE_WAVEFORM_DIR}/include
        ${DIGITAL_VOICE_WAVEFORM_DIR}
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface
        ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV)
    target_link_libraries(thumbdv_queue_test PRIVATE Threads::Threads)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_libraries(thumbdv_queue_test PRIVATE util)
    endif()
    if(APPLE)
        target_link_libraries(thumbdv_queue_test PRIVATE "-framework IOKit")
    endif()
    if(WIN32)
        target_link_libraries(thumbdv_queue_test PRIVATE ws2_32)
    endif()
    aether_enable_digital_voice_test_sanitizers(thumbdv_queue_test)
    add_test(NAME thumbdv_queue_test COMMAND thumbdv_queue_test)

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(thumbdv_worker_start_test
            tests/thumbdv_worker_start_test.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV/thumbDV.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/hal_buffer.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/utils.c)
        target_compile_definitions(thumbdv_worker_start_test PRIVATE _DEFAULT_SOURCE)
        target_include_directories(thumbdv_worker_start_test BEFORE PRIVATE
            ${DIGITAL_VOICE_WAVEFORM_DIR}/compat
            ${DIGITAL_VOICE_WAVEFORM_DIR}/include
            ${DIGITAL_VOICE_WAVEFORM_DIR}
            ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface
            ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV)
        target_link_libraries(thumbdv_worker_start_test PRIVATE Threads::Threads)
        target_link_options(thumbdv_worker_start_test PRIVATE
            LINKER:--wrap=sem_init
            LINKER:--wrap=pthread_create
            LINKER:--wrap=pthread_join
            LINKER:--wrap=pthread_setschedparam
            LINKER:--wrap=usleep
            LINKER:--wrap=output
            LINKER:--wrap=exit)
        aether_enable_digital_voice_test_sanitizers(thumbdv_worker_start_test)
        add_test(NAME thumbdv_worker_start_test COMMAND thumbdv_worker_start_test)

        # Exercise the Darwin shim with injected terminal operations and no device.
        add_executable(thumbdv_darwin_baud_test
            tests/thumbdv_darwin_baud_test.c
            ${DIGITAL_VOICE_WAVEFORM_DIR}/aether_serial_compat.c)
        target_compile_definitions(thumbdv_darwin_baud_test PRIVATE _DEFAULT_SOURCE __APPLE__)
        target_include_directories(thumbdv_darwin_baud_test PRIVATE
            tests/fixtures/darwin-serial
            ${DIGITAL_VOICE_WAVEFORM_DIR}/include)
        target_link_options(thumbdv_darwin_baud_test PRIVATE
            LINKER:--wrap=open LINKER:--wrap=close LINKER:--wrap=tcgetattr
            LINKER:--wrap=tcsetattr LINKER:--wrap=tcflush LINKER:--wrap=ioctl)
        aether_enable_digital_voice_test_sanitizers(thumbdv_darwin_baud_test)
        add_test(NAME thumbdv_darwin_baud_test COMMAND thumbdv_darwin_baud_test)
    endif()
endif()


# ── Unit test harnesses ──────────────────────────────────────────────────────
# Standalone DSP smoke tests. Built alongside the main target so they share
# the same toolchain and warning flags. Run manually with ./build/<target>.

add_executable(wdsp_wbfm_test tests/wdsp_wbfm_test.cpp)
target_link_libraries(wdsp_wbfm_test PRIVATE aethercore)
add_test(NAME wdsp_wbfm_test COMMAND wdsp_wbfm_test)
set_tests_properties(wdsp_wbfm_test PROPERTIES TIMEOUT 120)

# WdspChannel::txMeter(): TXA's ALC-gain sign, size and flush sentinel, driven
# offline through a transmit channel. No socket, no radio.
add_executable(wdsp_tx_meter_test tests/wdsp_tx_meter_test.cpp)
target_link_libraries(wdsp_tx_meter_test PRIVATE aethercore)
add_test(NAME wdsp_tx_meter_test COMMAND wdsp_tx_meter_test)

# WdspChannel: nothing from before a stop plays after the restart (transmit
# discard then key, a receive filter-length change, a stop then start on both
# directions). AetherSDR WDSP patch 7's flush. Offline.
add_executable(wdsp_channel_restart_remnant_test tests/wdsp_channel_restart_remnant_test.cpp)
target_link_libraries(wdsp_channel_restart_remnant_test PRIVATE aethercore)
add_test(NAME wdsp_channel_restart_remnant_test COMMAND wdsp_channel_restart_remnant_test)

add_executable(wdsp_channel_test tests/wdsp_channel_test.cpp)
target_link_libraries(wdsp_channel_test PRIVATE aethercore)
add_test(NAME wdsp_channel_test COMMAND wdsp_channel_test)
if(WIN32)
    # The Windows timer tick lengthens WDSP's bounded channel-stop waits.
    set_tests_properties(wdsp_channel_test PROPERTIES TIMEOUT 600)
endif()

# After TX the re-armed noise blanker blanks impulses and passes the signal from
# the first receive block; without the re-arm, TX silence gates the signal.
add_executable(wdsp_nb_hold_test tests/wdsp_nb_hold_test.cpp)
target_link_libraries(wdsp_nb_hold_test PRIVATE aethercore)
add_test(NAME wdsp_nb_hold_test COMMAND wdsp_nb_hold_test)
set_tests_properties(wdsp_nb_hold_test PROPERTIES TIMEOUT 30)

# Socket-free lifetime checks for the two process-global FFTW planners.
# Uses real NR2/NR4/NNR/RTL constructors and destructors, without radio sockets.
add_executable(fftw_planner_lock_test tests/fftw_planner_lock_test.cpp)
target_link_libraries(fftw_planner_lock_test PRIVATE aethercore Qt6::Core)
add_test(NAME fftw_planner_lock_test COMMAND fftw_planner_lock_test)
set_tests_properties(fftw_planner_lock_test PROPERTIES TIMEOUT 30)

# Socket-free shutdown join for the audio thread: waits while an FFTW planner
# lock is held elsewhere, still gives up on a non-planner stall (#6287).
add_executable(audio_thread_planner_join_test tests/audio_thread_planner_join_test.cpp)
target_link_libraries(audio_thread_planner_join_test PRIVATE aethercore Qt6::Core)
add_test(NAME audio_thread_planner_join_test COMMAND audio_thread_planner_join_test)
set_tests_properties(audio_thread_planner_join_test PROPERTIES TIMEOUT 60)

# Socket-free shared-pool admission and injected receiver lifetime tests. These
# foundations are compiled/tested even when the optional RTL USB driver is off.
add_executable(wdsp_channel_reservation_test tests/wdsp_channel_reservation_test.cpp)
target_link_libraries(wdsp_channel_reservation_test PRIVATE aethercore)
add_test(NAME wdsp_channel_reservation_test COMMAND wdsp_channel_reservation_test)
set_tests_properties(wdsp_channel_reservation_test PROPERTIES TIMEOUT 120)

# Tearing down a TX channel waits for the PureSignal correction thread before
# freeing what it uses (#6179, WDSP patch 22). POSIX FIFO; skips on Windows.
add_executable(wdsp_calcc_teardown_test tests/wdsp_calcc_teardown_test.cpp)
target_link_libraries(wdsp_calcc_teardown_test PRIVATE aethercore)
add_test(NAME wdsp_calcc_teardown_test COMMAND wdsp_calcc_teardown_test)
set_tests_properties(wdsp_calcc_teardown_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)

# Compiles src/core/NnrControls.h so its static_asserts are real, and pins the
# default markers the NNR tab draws. Header-only: the WDSP cross-check needs the
# facade that arrives with NnrFilter (RFC #5684 step 2).
add_executable(nnr_controls_test tests/nnr_controls_test.cpp)
target_link_libraries(nnr_controls_test PRIVATE aethercore)
add_test(NAME nnr_controls_test COMMAND nnr_controls_test)

# SpectralNR (NR2) regression coverage on the production processor (#5443).
# Deterministic synthetic audio only: no device, socket or settings store.
# spectral_nr_stream_test is the fast math, settings and callback-size set.
# The other three run seconds of audio per scenario, so they are split by cost
# and carry their own ceilings, which sanitizer builds scale again.
add_executable(spectral_nr_stream_test tests/spectral_nr_stream_test.cpp)
target_include_directories(spectral_nr_stream_test PRIVATE src)
target_link_libraries(spectral_nr_stream_test PRIVATE aethercore Qt6::Test)
add_test(NAME spectral_nr_stream_test COMMAND spectral_nr_stream_test)

add_executable(spectral_nr_quality_test tests/spectral_nr_quality_test.cpp)
target_include_directories(spectral_nr_quality_test PRIVATE src tests)
target_link_libraries(spectral_nr_quality_test PRIVATE aethercore)
add_test(NAME spectral_nr_quality_test COMMAND spectral_nr_quality_test)
set_tests_properties(spectral_nr_quality_test PROPERTIES TIMEOUT 90)

add_executable(nr2_agc_release_test tests/nr2_agc_release_test.cpp)
target_include_directories(nr2_agc_release_test PRIVATE src tests)
target_link_libraries(nr2_agc_release_test PRIVATE aethercore)
add_test(NAME nr2_agc_release_test COMMAND nr2_agc_release_test)
set_tests_properties(nr2_agc_release_test PROPERTIES TIMEOUT 90)

add_executable(nr2_agc_common_mode_test tests/nr2_agc_common_mode_test.cpp)
target_include_directories(nr2_agc_common_mode_test PRIVATE src tests)
target_link_libraries(nr2_agc_common_mode_test PRIVATE aethercore)
add_test(NAME nr2_agc_common_mode_test COMMAND nr2_agc_common_mode_test)
set_tests_properties(nr2_agc_common_mode_test PROPERTIES TIMEOUT 90)

# WDSP's post2 psychoacoustic stage as ported into SpectralNR. Pins the two
# parts that could not be copied verbatim: the band limit is a frequency
# derived from the live FFT geometry rather than WDSP's bin fraction, and the
# white term's level is a ratio rather than WDSP's constant, which only means
# what it means when paired with WDSP's own gain.
add_executable(nr2_post2_test tests/nr2_post2_test.cpp)
target_link_libraries(nr2_post2_test PRIVATE aethercore Qt6::Core)
add_test(NAME nr2_post2_test COMMAND nr2_post2_test)
set_tests_properties(nr2_post2_test PROPERTIES TIMEOUT 120)

# Real audio through WDSP's NNR: noise down, voice-shaped content through, the
# controls moving the result the direction they claim, and the NnrControls.h
# markers still describing the WDSP being linked.
# WDSP's AGC block outside a channel (#5704, #4836).
add_executable(wcp_agc_test tests/wcp_agc_test.cpp)
target_link_libraries(wcp_agc_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME wcp_agc_test COMMAND wcp_agc_test)

# Auto AGC's threshold follows the noise between words (#5704).
add_executable(auto_agc_noise_test tests/auto_agc_noise_test.cpp)
target_link_libraries(auto_agc_noise_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME auto_agc_noise_test COMMAND auto_agc_noise_test)

# AetherAGC: its place around the noise reduction, and the hand-off with the
# radio's AGC (#5704). No sockets, no audio device.
add_executable(aether_agc_test tests/aether_agc_test.cpp)
target_include_directories(aether_agc_test PRIVATE src tests)
target_link_libraries(aether_agc_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME aether_agc_test COMMAND aether_agc_test)

add_executable(nnr_filter_test tests/nnr_filter_test.cpp)
target_link_libraries(nnr_filter_test PRIVATE aethercore Qt6::Core)
add_test(NAME nnr_filter_test COMMAND nnr_filter_test)
set_tests_properties(nnr_filter_test PROPERTIES TIMEOUT 300)

# Every client RX NR method denoises L and R independently, as RN2 does: one
# side's output never depends on the other side's input, and a hard pan step
# settles within the filter's latency. Real NR2/NR4/NNR, plus DFNR and BNR
# when their model or GPU pack is present (nr_rate_domain_test covers those
# two everywhere through stand-in C APIs).
add_executable(nr_stereo_independence_test tests/nr_stereo_independence_test.cpp)
target_link_libraries(nr_stereo_independence_test PRIVATE aethercore Qt6::Core)
# Every filter/rate still runs all four stereo checks. Isolate their compute
# budgets so a slow neural filter cannot prevent later methods from running.
foreach(_method IN ITEMS nr2 nr4 nnr dfnr bnr)
    foreach(_rate IN ITEMS 24000 48000)
        add_test(NAME nr_stereo_independence_${_method}_${_rate}_test
            COMMAND nr_stereo_independence_test --method=${_method} --rate=${_rate})
        set_tests_properties(nr_stereo_independence_${_method}_${_rate}_test
            PROPERTIES TIMEOUT 300 SKIP_RETURN_CODE 77)
    endforeach()
endforeach()

add_executable(rtl_receiver_registry_test tests/rtl_receiver_registry_test.cpp)
target_link_libraries(rtl_receiver_registry_test PRIVATE aethercore Qt6::Core)
add_test(NAME rtl_receiver_registry_test COMMAND rtl_receiver_registry_test)
set_tests_properties(rtl_receiver_registry_test PROPERTIES TIMEOUT 120)

# HL2 Metis protocol — pure wire encode/decode, standalone (no Qt / aethercore).
add_executable(hl2_metis_protocol_test
    tests/hl2_metis_protocol_test.cpp
    src/core/backends/hl2/MetisProtocol.cpp)
target_include_directories(hl2_metis_protocol_test PRIVATE src)
add_test(NAME hl2_metis_protocol_test COMMAND hl2_metis_protocol_test)

# HL2 hardware-variant options — which board is on the other end (bare HL2,
# HL2+ with the AK4951 codec, SquareSDR 2), the dither bit's three
# incompatible meanings, the companion filter board's receive/transmit split,
# the CL1 VersaClock sequence and the EP2 audio slot. Same shape as the target
# above: pure policy plus pure wire, no Qt, no aethercore, no socket.
add_executable(hl2_hardware_options_test
    tests/hl2_hardware_options_test.cpp
    src/core/backends/hl2/MetisProtocol.cpp)
target_include_directories(hl2_hardware_options_test PRIVATE src)
add_test(NAME hl2_hardware_options_test COMMAND hl2_hardware_options_test)

# The same document where it meets the settings store: the save/load round
# trip, the read-modify-write that keeps a newer build's field alive, and the
# empty-serial case that would otherwise write the family-wide default row.
# Needs AppSettings and therefore Qt, which is why it is a second target rather
# than more of the pure-policy one above. Still socket-free and radio-free: the
# two connectRadio() calls (§4f) take the boardMaxRx seam and are abandoned in
# the same turn, so MetisClient::start() never runs. They still wait out the
# WDSP channel opens (TestDspBuildWait.h), which on a cold FFTW wisdom cache
# can take tens of seconds; that is the planner, not a hang in this test.
add_executable(hl2_hardware_document_test
    tests/hl2_hardware_document_test.cpp)
target_include_directories(hl2_hardware_document_test PRIVATE src tests)
target_link_libraries(hl2_hardware_document_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_hardware_document_test COMMAND hl2_hardware_document_test)

# The AK4951 companion board's gateware CW sidetone registers 0x0f/0x10
# (#7651): encoder bytes, the rotation on an AK4951 board and never on a bare
# HL2, and the backend mirroring sidetone switch, monitor gain and pitch.
# Socket-free, through the MetisClientTestAccess friend seam.
add_executable(hl2_ak4951_sidetone_test
    tests/hl2_ak4951_sidetone_test.cpp)
target_include_directories(hl2_ak4951_sidetone_test PRIVATE src tests)
target_link_libraries(hl2_ak4951_sidetone_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_ak4951_sidetone_test COMMAND hl2_ak4951_sidetone_test)

# The AK4951 companion board's gateware keyer register 0x0b (#7651): encoder
# bytes against the RTL's decode, the rotation on an AK4951 board and never on a
# bare HL2, and the backend mirroring the CW sidebar's speed, iambic and swap.
add_executable(hl2_ak4951_keyer_test
    tests/hl2_ak4951_keyer_test.cpp)
target_include_directories(hl2_ak4951_keyer_test PRIVATE src tests)
target_link_libraries(hl2_ak4951_keyer_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_ak4951_keyer_test COMMAND hl2_ak4951_keyer_test)

# The AK4951 gateware keyer's hang time in register 0x10 (#7870): the CW
# break-in delay reaches it, clamped to 10 bits, only while the keyer reports
# idle, Break In on or off alike, and never on a bare HL2.
add_executable(hl2_ak4951_hang_time_test
    tests/hl2_ak4951_hang_time_test.cpp)
target_include_directories(hl2_ak4951_hang_time_test PRIVATE src tests)
target_link_libraries(hl2_ak4951_hang_time_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_ak4951_hang_time_test COMMAND hl2_ak4951_hang_time_test)

# The CL1 external reference, in the two places it fails silently: the OFF-table
# recovery record (released only on a CONFIRMED send, kept per radio) and the
# connect that restores "CL1 on" beside a stale manual ppb. Nothing about CL1 is
# readable back from the radio, so these are observable here or nowhere.
# Socket-free both halves: Part A injects transport state through the
# MetisClientTestAccess friend seam, Part B uses the boardMaxRx connect that
# skips the discovery socket.
add_executable(hl2_cl1_reference_test
    tests/hl2_cl1_reference_test.cpp)
target_include_directories(hl2_cl1_reference_test PRIVATE src tests)
target_link_libraries(hl2_cl1_reference_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_cl1_reference_test COMMAND hl2_cl1_reference_test)

add_executable(hl2_level_cal_test
    tests/hl2_level_cal_test.cpp)
target_include_directories(hl2_level_cal_test PRIVATE src tests)
target_link_libraries(hl2_level_cal_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_level_cal_test COMMAND hl2_level_cal_test)

# HL2 wideband bandscope (EP4) parser — the 12-bit ADC codes, the 20-bit
# sequence counter and its forward-gap guard. Same shape as the target above:
# compiles MetisProtocol.cpp directly, no Qt, no aethercore, no socket. Its
# sequence expectations replay tests/Hl2Ep4ArrivalsD94.h, a recorded bench leg.
add_executable(hl2_ep4_bandscope_test
    tests/hl2_ep4_bandscope_test.cpp
    src/core/backends/hl2/MetisProtocol.cpp)
target_include_directories(hl2_ep4_bandscope_test PRIVATE src tests)
add_test(NAME hl2_ep4_bandscope_test COMMAND hl2_ep4_bandscope_test)

# HL2 bandscope headroom — the pure decisions built on the parser above: what a
# block says about converter headroom, what the gate's duty cycle costs that
# reading, and how it pairs with the continuous clip flag. Same shape again:
# MetisProtocol.cpp for Ep4Stats::peakDbfs(), no Qt, no socket.
add_executable(hl2_bandscope_headroom_test
    tests/hl2_bandscope_headroom_test.cpp
    src/core/backends/hl2/MetisProtocol.cpp)
target_include_directories(hl2_bandscope_headroom_test PRIVATE src tests)
add_test(NAME hl2_bandscope_headroom_test COMMAND hl2_bandscope_headroom_test)

# HL2 IO-board push scheduling — pure policy, standalone (no Qt, no radio).
add_executable(hl2_io_board_policy_test
    tests/hl2_io_board_policy_test.cpp
)
target_include_directories(hl2_io_board_policy_test PRIVATE src)
add_test(NAME hl2_io_board_policy_test COMMAND hl2_io_board_policy_test)

# ANAN P2 protocol — pure wire encode/decode, standalone (no Qt / aethercore).
# Direct port of the live-validated anan/spike/phase1a.py spike (aetherd ANAN
# P2 Phase 1a), run against a real ANAN-G2 on the bench.
add_executable(anan_p2_protocol_test
    tests/anan_p2_protocol_test.cpp
    src/core/backends/anan/P2Protocol.cpp)
target_include_directories(anan_p2_protocol_test PRIVATE src)
add_test(NAME anan_p2_protocol_test COMMAND anan_p2_protocol_test)

# ANAN RX DSP — IQ -> WdspChannel demod + AnanPanAnalyzer (WDSP analyzer). Links aethercore
# (WDSP+FFTW), unlike anan_p2_protocol_test above. Read this file's header
# comment before touching expected values here — the handedness pin is
# bench-confirmed (radiocert rx + independent RSP1B), not a guess.
add_executable(anan_rxdsp_handedness_test tests/anan_rxdsp_handedness_test.cpp)
target_include_directories(anan_rxdsp_handedness_test PRIVATE src)
target_link_libraries(anan_rxdsp_handedness_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME anan_rxdsp_handedness_test COMMAND anan_rxdsp_handedness_test)

# ANAN FM receive is bounded by WDSP's FM limiter with the panel at unity in FM
# only (#7252): built, live, mid-rebuild, and USB unchanged. Offline, no socket.
add_executable(anan_rxdsp_fm_limiter_test tests/anan_rxdsp_fm_limiter_test.cpp)
target_include_directories(anan_rxdsp_fm_limiter_test PRIVATE src)
target_link_libraries(anan_rxdsp_fm_limiter_test PRIVATE aethercore Qt6::Core)
add_test(NAME anan_rxdsp_fm_limiter_test COMMAND anan_rxdsp_fm_limiter_test)

# ANAN backend -- IRadioBackend implementor. Pieces testable without a live
# radio: capabilities() defaults, mode-string parsing, CW BFO math, the
# passband-reset-only-on-actual-mode-change idempotence rule, and RX2's open,
# close and restore with its DSP builds held (no socket, no WDSP build).
add_executable(anan_backend_test tests/anan_backend_test.cpp)
target_include_directories(anan_backend_test PRIVATE src tests)
target_link_libraries(anan_backend_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME anan_backend_test COMMAND anan_backend_test)

# The speaker mix of host-demodulated receivers (ANAN's RX1 + RX2): one
# receiver passed through untouched, the aligned sum and its clamp, the stall
# lag, whole frames, activation. Pure: no Qt, no DSP.
add_executable(receiver_audio_mixer_test
    tests/receiver_audio_mixer_test.cpp
    src/core/ReceiverAudioMixer.cpp)
target_include_directories(receiver_audio_mixer_test PRIVATE src)
add_test(NAME receiver_audio_mixer_test COMMAND receiver_audio_mixer_test)

# Socket-free NB publication/readback: actual backend and DSP, injected model
# connection receipts and direct bridge dispatch; no transport is started.
add_executable(anan_noise_blanker_readback_test tests/anan_noise_blanker_readback_test.cpp)
target_include_directories(anan_noise_blanker_readback_test PRIVATE src tests)
target_link_libraries(anan_noise_blanker_readback_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME anan_noise_blanker_readback_test COMMAND anan_noise_blanker_readback_test)
set_tests_properties(anan_noise_blanker_readback_test PROPERTIES TIMEOUT 120)

# The desktop's RIT control reaches the ANAN receiver through RadioModel's typed
# slice-control dispatch (#7255). Socket-free: P2Client is never started.
add_executable(anan_desktop_rit_test tests/anan_desktop_rit_test.cpp)
target_include_directories(anan_desktop_rit_test PRIVATE src tests)
target_link_libraries(anan_desktop_rit_test PRIVATE aethercore Qt6::Core)
add_test(NAME anan_desktop_rit_test COMMAND anan_desktop_rit_test)

# ANAN speaker stream (DDC Audio, PC -> radio) -- the SEND PLUMBING: queue,
# whole-packet boundary, sequence counter, overflow policy and enable gate, read
# from the datagrams P2Client really sends. Loopback only, no radio.
# Binds 127.0.0.1:1028 (kSpeakerAudioPort).
add_executable(anan_speaker_audio_test tests/anan_speaker_audio_test.cpp)
target_include_directories(anan_speaker_audio_test PRIVATE src tests)
target_link_libraries(anan_speaker_audio_test
    PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME anan_speaker_audio_test COMMAND anan_speaker_audio_test)
# Exit 77 == the speaker port was already held, so nothing could be observed.
# Without this property that is a green pass with zero checks.
set_tests_properties(anan_speaker_audio_test PROPERTIES SKIP_RETURN_CODE 77)

# ANAN discovery targets: directed broadcasts for distinct attached subnets,
# retaining the global broadcast and excluding /31 and /32 point-to-point links.
# Two NICs sharing a subnet still use the preferred route. Also discovery's log
# lines (#6299): failed bind, no subnet, failed send, a run of unanswered
# sweeps, each once per occurrence, captured off aether.discovery. Pure address
# arithmetic and bookkeeping: nothing is sent and no socket is opened.
add_executable(anan_discovery_test tests/anan_discovery_test.cpp)
target_include_directories(anan_discovery_test PRIVATE src)
target_link_libraries(anan_discovery_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME anan_discovery_test COMMAND anan_discovery_test)

# The three-state noise blanker at the model boundary: SliceModel only, no
# radio, no backend and no DSP. Pins that nbOn() keeps its old meaning for the
# bool consumers (rigctl/SmartCat/TCI/MIDI), that one intent carries kind+level+
# fill, and that a radio's bool echo cannot downgrade a host NB2 to NB.
add_executable(noise_blanker_kind_model_test tests/noise_blanker_kind_model_test.cpp)
target_include_directories(noise_blanker_kind_model_test PRIVATE src tests)
target_link_libraries(noise_blanker_kind_model_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME noise_blanker_kind_model_test COMMAND noise_blanker_kind_model_test)
set_tests_properties(noise_blanker_kind_model_test PROPERTIES TIMEOUT 120)

# The blanker signals fire only on a real change (#7475): an unchanged echo of
# nb, nbKind or nbFill through applyChanges emits nothing, a changed one emits
# once, and a bare nb=true echo still cannot downgrade a host kind.
# Socket-free: a SliceModel and its signals.
add_executable(slice_nb_emit_test tests/slice_nb_emit_test.cpp)
target_include_directories(slice_nb_emit_test PRIVATE src tests)
target_link_libraries(slice_nb_emit_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME slice_nb_emit_test COMMAND slice_nb_emit_test)

# The NB2 write path is capability-gated like its read counterpart. `get hostnb`
# already refuses without RadioCapabilities::hasHostNoiseBlanker; without the
# same check on `slice dsp nb2` a bridge caller puts a Flex or Icom slice into
# Advanced, where it sticks (a radio's bool echo cannot downgrade a host kind)
# and relabels the NB button "NB2" on a radio that has none. Socket-free: stub
# backend, injected slice, dispatcher called directly.
add_executable(automation_nb2_capability_test tests/automation_nb2_capability_test.cpp)
target_include_directories(automation_nb2_capability_test PRIVATE src tests)
target_link_libraries(automation_nb2_capability_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME automation_nb2_capability_test COMMAND automation_nb2_capability_test)
set_tests_properties(automation_nb2_capability_test PROPERTIES TIMEOUT 120)

# IcomCIV wire layers — pure encode/decode, standalone (no Qt / aethercore).
# An Icom networked radio is two protocols stacked: CI-V is the command plane
# and RS-BA1 is the UDP transport it travels inside. Both halves unit-test
# without a socket, and CivCodec is deliberately transport-free so a future
# USB / local-serial mode reuses it unchanged.
add_executable(icom_protocol_test
    tests/icom_protocol_test.cpp
    src/core/backends/icom/IcomProtocol.cpp)
target_include_directories(icom_protocol_test PRIVATE src)
add_test(NAME icom_protocol_test COMMAND icom_protocol_test)

add_executable(icom_civ_test
    tests/icom_civ_test.cpp
    src/core/backends/icom/CivCodec.cpp)
target_include_directories(icom_civ_test PRIVATE src)
add_test(NAME icom_civ_test COMMAND icom_civ_test)

add_executable(icom_memory_test
    tests/icom_memory_test.cpp
    src/core/backends/icom/IcomMemoryCodec.cpp
    src/core/backends/icom/IcomModels.cpp
    src/core/backends/icom/IcomMeters.cpp
    src/core/backends/icom/CivCodec.cpp)
target_include_directories(icom_memory_test PRIVATE src)
add_test(NAME icom_memory_test COMMAND icom_memory_test)

add_executable(icom_civ_scheduler_test
    tests/icom_civ_scheduler_test.cpp
    $<TARGET_OBJECTS:aether_test_tx_coordinator>
    src/core/backends/icom/IcomCivScheduler.cpp
    src/core/backends/icom/CivCodec.cpp)
target_include_directories(icom_civ_scheduler_test PRIVATE src)
target_link_libraries(icom_civ_scheduler_test PRIVATE Qt6::Core)
add_test(NAME icom_civ_scheduler_test COMMAND icom_civ_scheduler_test)

# Socket-free PR #5436 coverage recovered from the retired capability fixture.
# Uses an unstarted IcomSession and direct frame/state injection; never binds.
add_executable(icom_control_profile_test tests/icom_control_profile_test.cpp)
target_include_directories(icom_control_profile_test PRIVATE src tests)
target_link_libraries(icom_control_profile_test PRIVATE aethercore Qt6::Core)
add_test(NAME icom_control_profile_test COMMAND icom_control_profile_test)

# Socket-free backend incident-state transition. Positive session convergence
# is certified against real firmware through the automation bridge.
add_executable(icom_incident_telemetry_test
    tests/icom_incident_telemetry_test.cpp)
target_include_directories(icom_incident_telemetry_test PRIVATE src)
target_link_libraries(icom_incident_telemetry_test PRIVATE aethercore Qt6::Core)
add_test(NAME icom_incident_telemetry_test COMMAND icom_incident_telemetry_test)

# Pure state-machine coverage: no WebSocket, network socket, or radio fixture.
add_executable(icom_tci_unkey_settle_test
    tests/icom_tci_unkey_settle_test.cpp)
target_include_directories(icom_tci_unkey_settle_test PRIVATE src)
add_test(NAME icom_tci_unkey_settle_test COMMAND icom_tci_unkey_settle_test)

add_executable(icom_scope_test
    tests/icom_scope_test.cpp
    src/core/backends/icom/IcomScope.cpp
    src/core/backends/icom/CivCodec.cpp)
target_include_directories(icom_scope_test PRIVATE src)
add_test(NAME icom_scope_test COMMAND icom_scope_test)

add_executable(icom_audio_test
    tests/icom_audio_test.cpp
    src/core/backends/icom/IcomAudio.cpp
    src/core/backends/icom/IcomProtocol.cpp)
target_include_directories(icom_audio_test PRIVATE src)
add_test(NAME icom_audio_test COMMAND icom_audio_test)

# IcomCIV phases 4-5 — meter calibration curves, the poll scheduler (driven by
# a synthetic clock), and the per-model capability table.
add_executable(icom_meters_test
    tests/icom_meters_test.cpp
    src/core/backends/icom/IcomMeters.cpp
    src/core/backends/icom/IcomModels.cpp
    src/core/backends/icom/IcomControls.cpp
    src/core/backends/icom/CivCodec.cpp)
target_include_directories(icom_meters_test PRIVATE src)
add_test(NAME icom_meters_test COMMAND icom_meters_test)

# Socket-free lifecycle policy for the IC-705 one-shot NTP access command.
add_executable(icom_ntp_access_test tests/icom_ntp_access_test.cpp)
target_include_directories(icom_ntp_access_test PRIVATE src)
target_link_libraries(icom_ntp_access_test PRIVATE aethercore Qt6::Core)
add_test(NAME icom_ntp_access_test COMMAND icom_ntp_access_test)

# Socket-free injected-transport coverage for the IC-705 23 00/01 position
# decode and the 0167-0169 / 1A 08 clock read-backs: frames go straight into
# IcomCivBackend::onCivFrame, no fake peer.
add_executable(icom_gps_readback_test tests/icom_gps_readback_test.cpp)
target_include_directories(icom_gps_readback_test PRIVATE src)
target_link_libraries(icom_gps_readback_test PRIVATE aethercore Qt6::Core)
add_test(NAME icom_gps_readback_test COMMAND icom_gps_readback_test)

# Socket-free backend-seam coverage for IC-9700 relative-Po conversion,
# per-deck watt derivation, sibling-model isolation, and unkey clearing.
add_executable(icom_power_derivation_test
    tests/icom_power_derivation_test.cpp)
target_include_directories(icom_power_derivation_test PRIVATE src)
target_link_libraries(icom_power_derivation_test PRIVATE
    aethercore Qt6::Core Qt6::Test)
add_test(NAME icom_power_derivation_test COMMAND icom_power_derivation_test)

add_executable(icom_power_unit_test tests/icom_power_unit_test.cpp)
target_include_directories(icom_power_unit_test PRIVATE src)
target_link_libraries(icom_power_unit_test PRIVATE aethercore Qt6::Core)
add_test(NAME icom_power_unit_test COMMAND icom_power_unit_test)

# Socket-free CI-V identity and late TX-audio lifecycle. IcomSession is never
# started; literal replies enter the existing injected frame-handler seam.
add_executable(icom_identity_test tests/icom_identity_test.cpp)
target_include_directories(icom_identity_test PRIVATE src)
target_link_libraries(icom_identity_test PRIVATE aethercore Qt6::Core)
add_test(NAME icom_identity_test COMMAND icom_identity_test)

# Socket-free coverage for the Icom PTT seam contract (#5311): setKeying() is
# intent, the decoded 1C 00 readback is state, a contradicting readback after
# an unkey is republished, the key-on window is bounded, and the TX-audio gate
# follows intent inside that window. Frames are injected through the same test
# seam as icom_power_derivation_test — no session, no UDP peer.
add_executable(icom_ptt_authority_test
    tests/icom_ptt_authority_test.cpp)
target_include_directories(icom_ptt_authority_test PRIVATE src)
target_link_libraries(icom_ptt_authority_test PRIVATE
    aethercore Qt6::Core)
add_test(NAME icom_ptt_authority_test COMMAND icom_ptt_authority_test)

# Socket-free RS-BA1 lease correlation and echo filtering. IcomSession is never
# started; control packets go through IcomStream's test writer and back in via
# the session's private payload slots.
add_executable(icom_session_lease_test tests/icom_session_lease_test.cpp)
target_include_directories(icom_session_lease_test PRIVATE src)
target_link_libraries(icom_session_lease_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME icom_session_lease_test COMMAND icom_session_lease_test)

# Socket-free IcomCivBackend seam policy: stale generations, TX guards and
# drive restore, compound mode and passband writes, pan intents, RX audio rate,
# trace tags, lease diagnostics and scrub. Unstarted IcomSession; frames are
# read from the backend's trace and replies enter onCivFrame directly.
add_executable(icom_backend_seam_test tests/icom_backend_seam_test.cpp)
target_include_directories(icom_backend_seam_test PRIVATE src tests)
target_link_libraries(icom_backend_seam_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME icom_backend_seam_test COMMAND icom_backend_seam_test)

# Socket-free automatic networked Icom modulation input routing (#7658, #6474):
# idle-TX gate, WLAN/LAN selection, per-radio opt-out, operator override,
# refused writes, readback mismatch, reconnect, dual-receiver DATA1-3, restore.
add_executable(icom_modulation_routing_test tests/icom_modulation_routing_test.cpp)
target_include_directories(icom_modulation_routing_test PRIVATE src tests)
target_link_libraries(icom_modulation_routing_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME icom_modulation_routing_test COMMAND icom_modulation_routing_test)

# Socket-free CI-V stall policy: IC-9700 0x04 restart ladder vs warn-only for
# other models. Waits ~5 s once for the backend's monotonic clock to pass the
# stall threshold; the serial stream is a never-bound IcomStream test writer.
add_executable(icom_civ_stall_test tests/icom_civ_stall_test.cpp)
target_include_directories(icom_civ_stall_test PRIVATE src)
target_link_libraries(icom_civ_stall_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME icom_civ_stall_test COMMAND icom_civ_stall_test)
set_tests_properties(icom_civ_stall_test PROPERTIES TIMEOUT 30)

# Socket-free: RadioModel applies the IC-9700 per-deck PA ceiling from the
# production IcomCivBackend's capabilities as the reported frequency moves.
add_executable(icom_power_clamp_model_test tests/icom_power_clamp_model_test.cpp)
target_include_directories(icom_power_clamp_model_test PRIVATE src tests)
target_link_libraries(icom_power_clamp_model_test PRIVATE aethercore Qt6::Core)
add_test(NAME icom_power_clamp_model_test COMMAND icom_power_clamp_model_test)

# IcomCIV live probe — REQUIRES A REAL RADIO, so deliberately NOT registered
# with add_test(). Receive-only: it never sends a PTT command.
#   cmake --build build --target icom_live_probe
#   ./build/icom_live_probe ic-705.local <user> <password>
# not registered: manual probe requiring a real Icom radio.
add_executable(icom_live_probe EXCLUDE_FROM_ALL
    tests/icom_live_probe.cpp)
target_include_directories(icom_live_probe PRIVATE src)
target_link_libraries(icom_live_probe PRIVATE aethercore Qt6::Core Qt6::Network)

# IcomCIV live CI-V ADDRESS probe — also REQUIRES A REAL RADIO, also EXCLUDE_FROM_ALL.
# Drives IcomCivBackend (not IcomSession) because the address resolution under
# test lives there, and reports ALIVE/DEAD on whether a frequency ever arrived —
# a wrong CI-V address fails silently, so "it connected" proves nothing.
#   cmake --build build --target icom_live_civ_probe
#   ICOM_USER=.. ICOM_PW=.. ./build/icom_live_civ_probe 172.17.0.96          # auto
#   ICOM_USER=.. ICOM_PW=.. ./build/icom_live_civ_probe 172.17.0.96 A4 pin   # typed
# Credentials come from the environment, never argv: argv is world-readable
# through /proc for the life of the process.
# not registered: manual CI-V address probe requiring a real Icom radio.
add_executable(icom_live_civ_probe EXCLUDE_FROM_ALL tests/icom_live_civ_probe.cpp)
target_include_directories(icom_live_civ_probe PRIVATE src)
target_link_libraries(icom_live_civ_probe PRIVATE aethercore Qt6::Core Qt6::Network)

# HL2 live band-filter probe — REQUIRES REAL HARDWARE, so deliberately NOT
# registered with add_test(). Build it and run it by hand against a radio:
#   cmake --build build --target hl2_live_band_filter_probe
#   ./build/hl2_live_band_filter_probe 192.168.1.21
# not registered: manual band-filter probe requiring a real Hermes-Lite 2.
add_executable(hl2_live_band_filter_probe EXCLUDE_FROM_ALL
    tests/hl2_live_band_filter_probe.cpp)
target_include_directories(hl2_live_band_filter_probe PRIVATE src)
target_link_libraries(hl2_live_band_filter_probe PRIVATE aethercore Qt6::Core Qt6::Network)

# HL2 receiver-count restart — a fake radio that "loses" a metis-start, proving
# the restart retries it and that the recovery is not mistaken for a reconnect.
# Retained until the same dropped-packet assertion has a socket-free injected
# transport/state-machine replacement; radiocert cannot prove this non-event.
add_executable(hl2_receiver_count_restart_test tests/hl2_receiver_count_restart_test.cpp)
target_include_directories(hl2_receiver_count_restart_test PRIVATE src)
target_link_libraries(hl2_receiver_count_restart_test
    PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME hl2_receiver_count_restart_test COMMAND hl2_receiver_count_restart_test)

# HL2 receiver-count restart pacing (#5678 row 3.5) — the stop/prime/start
# sequence is spaced by a timer on MetisClient's thread instead of msleep, so
# EP2 keeps flowing and setReceiverCount() returns at once. Socket-free: C&C and
# run/stop datagrams go to injected sinks, EP6 is fed to handleDatagram().
add_executable(hl2_receiver_count_restart_paced_test
    tests/hl2_receiver_count_restart_paced_test.cpp)
target_include_directories(hl2_receiver_count_restart_paced_test PRIVATE src)
target_link_libraries(hl2_receiver_count_restart_paced_test
    PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_receiver_count_restart_paced_test
         COMMAND hl2_receiver_count_restart_paced_test)

# HL2 per-receiver index-space map — standalone, needs only QtCore for QString.
add_executable(hl2_receivers_test
    tests/hl2_receivers_test.cpp
    src/core/backends/hl2/Hl2Receivers.cpp)
target_include_directories(hl2_receivers_test PRIVATE src)
target_link_libraries(hl2_receivers_test PRIVATE Qt6::Core)
add_test(NAME hl2_receivers_test COMMAND hl2_receivers_test)

# HL2 spectrum (FFT panadapter). This compiled Hl2Spectrum.cpp standalone
# against FFTW3 with no Qt at all, which stopped working when the class took
# WdspChannel::fftwSetupLock() to serialise the process-global FFTW planner:
# WdspChannel.h includes <QMetaType>, and the lock is defined in
# WdspChannel.cpp. Links aethercore for both, like its RX-DSP siblings below.
add_executable(hl2_spectrum_test tests/hl2_spectrum_test.cpp)
target_include_directories(hl2_spectrum_test PRIVATE src ${FFTW3_INCLUDE_DIRS})
target_link_libraries(hl2_spectrum_test PRIVATE aethercore Qt6::Core ${FFTW3_LIBRARIES})
add_test(NAME hl2_spectrum_test COMMAND hl2_spectrum_test)

add_executable(hl2_spectrum_rate_test tests/hl2_spectrum_rate_test.cpp)
target_include_directories(hl2_spectrum_rate_test PRIVATE src)
target_link_libraries(hl2_spectrum_rate_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_spectrum_rate_test COMMAND hl2_spectrum_rate_test)

# #6092: squelch level -> pan scale. The HL2 amsq gate referred to the LNA
# against on8st's measured rows, each backend's squelchLevelScale record, and
# the drawn line against a synthetic carrier through Hl2Spectrum. Backends are
# constructed cold; no socket, no radio.
add_executable(squelch_level_scale_test tests/squelch_level_scale_test.cpp)
target_include_directories(squelch_level_scale_test PRIVATE src tests ${FFTW3_INCLUDE_DIRS})
target_link_libraries(squelch_level_scale_test PRIVATE aethercore Qt6::Core ${FFTW3_LIBRARIES})
add_test(NAME squelch_level_scale_test COMMAND squelch_level_scale_test)

# #5678 row 2.1 on HL2: FFT AVG as a time constant in Hl2Spectrum (RFC #5782).
# The mapping, the variance reduction on noise against theory, fps-invariance of
# the step response (with a frame-depth control), the domain toggle, the retune
# drop (average and held window), and re-application across an Hl2RxDsp rebuild.
add_executable(hl2_pan_averaging_test tests/hl2_pan_averaging_test.cpp)
target_include_directories(hl2_pan_averaging_test PRIVATE src ${FFTW3_INCLUDE_DIRS})
target_link_libraries(hl2_pan_averaging_test PRIVATE aethercore Qt6::Core Qt6::Network ${FFTW3_LIBRARIES})
add_test(NAME hl2_pan_averaging_test COMMAND hl2_pan_averaging_test)

# Transport discontinuities must invalidate partial FFTs before IQ delivery.
# Covers both spectrum classes, both DSP stages, and both production ingest
# handlers through socket-free friend seams. Qt6::Network is needed by the
# clients, but neither client is started and no socket is created or bound.
add_executable(spectrum_sequence_gap_test tests/spectrum_sequence_gap_test.cpp)
target_include_directories(spectrum_sequence_gap_test PRIVATE src tests)
target_link_libraries(spectrum_sequence_gap_test
    PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME spectrum_sequence_gap_test COMMAND spectrum_sequence_gap_test)

# HL2 RX DSP — IQ -> WdspChannel demod + Hl2Spectrum. Links aethercore (WDSP+FFTW).
add_executable(hl2_rxdsp_test tests/hl2_rxdsp_test.cpp)
target_include_directories(hl2_rxdsp_test PRIVATE src)
target_link_libraries(hl2_rxdsp_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME hl2_rxdsp_test COMMAND hl2_rxdsp_test)

# #5498 — how many milliseconds of PRE-MUTE content persist across the mute edge,
# and how much of the live input DURING the over leaks out? Two in-passband tone
# markers and a matched filter, in place of a listening judgement. Note what this
# is NOT: #5498 also asks how long receive audio is lost and how abruptly it
# returns, and neither is measurable here — nothing new is fed after the unmute,
# by design, so there is no absence to time. The AGC is switched off in the
# fixture so the decay shape is the RX filter's. Asserts its detector controls
# and that live input stays below -20 dB during mute. The measured durations
# are reported, never compared to a retyped copy of kRxFilterTaps. Qt6::Test is
# deliberately not linked — this fixture uses no QTest.
add_executable(hl2_rxdsp_unmute_staleness_test tests/hl2_rxdsp_unmute_staleness_test.cpp)
target_include_directories(hl2_rxdsp_unmute_staleness_test PRIVATE src)
target_link_libraries(hl2_rxdsp_unmute_staleness_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_rxdsp_unmute_staleness_test COMMAND hl2_rxdsp_unmute_staleness_test)

# #5498: the band's return after an unkey is the RX chain's latency plus the
# unmute fade-in, not lost audio, and outside CW the RX bandpass runs at
# minimum phase to shorten it.
# A real Hl2RxDsp fed a tone that stays on the air across the mute; socket-free.
add_executable(hl2_rxdsp_unmute_return_test tests/hl2_rxdsp_unmute_return_test.cpp)
target_include_directories(hl2_rxdsp_unmute_return_test PRIVATE src)
target_link_libraries(hl2_rxdsp_unmute_return_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_rxdsp_unmute_return_test COMMAND hl2_rxdsp_unmute_return_test)

# #8057: a non-blocking Hl2RxDsp exchanges a block only when WDSP's output is
# ready. A real Hl2RxDsp at 384 kHz with the WDSP worker held at its handoff;
# checks no underrun, conserved audio, no stale-block repeat; socket-free.
add_executable(hl2_rx_output_ready_test tests/hl2_rx_output_ready_test.cpp)
target_include_directories(hl2_rx_output_ready_test PRIVATE src)
target_link_libraries(hl2_rx_output_ready_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_rx_output_ready_test COMMAND hl2_rx_output_ready_test)
set_tests_properties(hl2_rx_output_ready_test PROPERTIES TIMEOUT 120)

# #5942: the HL2 RX chain opens RXA's panel at unity, not WDSP's 4.0. A real
# Hl2RxDsp fed a known tone; socket-free.
add_executable(hl2_rx_panel_gain_test tests/hl2_rx_panel_gain_test.cpp)
target_include_directories(hl2_rx_panel_gain_test PRIVATE src)
target_link_libraries(hl2_rx_panel_gain_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_rx_panel_gain_test COMMAND hl2_rx_panel_gain_test)

# #5578 / #5678 row 4.1: the RX bandpass length follows mode, passband and
# notch count, so CW opens short and buys 8192 taps only when a notch or a
# narrow filter needs them. Measures the magnitude response and onset latency
# at each length through a real WdspChannel, then the policy and the live
# switch through a real Hl2RxDsp; socket-free.
add_executable(hl2_rxdsp_adaptive_taps_test tests/hl2_rxdsp_adaptive_taps_test.cpp)
target_include_directories(hl2_rxdsp_adaptive_taps_test PRIVATE src)
target_link_libraries(hl2_rxdsp_adaptive_taps_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_rxdsp_adaptive_taps_test COMMAND hl2_rxdsp_adaptive_taps_test)

# WDSP patch 14 (#5954): a minimum-phase FIR core frees its design workspace
# after each design, so a minimum-phase RX channel holds no more WDSP
# allocations than a linear one, before or after filter changes. Counts the
# WDSP port's own live allocations; socket-free.
add_executable(wdsp_minphase_workspace_test tests/wdsp_minphase_workspace_test.cpp)
target_include_directories(wdsp_minphase_workspace_test PRIVATE src)
target_link_libraries(wdsp_minphase_workspace_test PRIVATE aethercore)
add_test(NAME wdsp_minphase_workspace_test COMMAND wdsp_minphase_workspace_test)

# The host-side impulse noise blanker (WDSP ANB) ahead of the demodulator. The
# HL2 runs no firmware DSP, so this stage is the only noise blanker the radio
# has and there is no wire traffic to assert against — the test measures the
# audio instead.
add_executable(hl2_noise_blanker_test tests/hl2_noise_blanker_test.cpp)
target_include_directories(hl2_noise_blanker_test PRIVATE src)
target_link_libraries(hl2_noise_blanker_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME hl2_noise_blanker_test COMMAND hl2_noise_blanker_test)

# The receive AGC, manual notch and squelch, measured at the audio of the real
# Hl2RxDsp (offline, sample-counted, no sockets or audio device).
add_executable(hl2_rxdsp_agc_test tests/hl2_rxdsp_agc_test.cpp)
target_include_directories(hl2_rxdsp_agc_test PRIVATE src)
target_link_libraries(hl2_rxdsp_agc_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_rxdsp_agc_test COMMAND hl2_rxdsp_agc_test)

# The multi-slice speaker mix keeps one slice bit-identical and stops two
# AGC-levelled slices passing full scale at high AGC ceilings: real Hl2RxDsp
# chains into Hl2Backend::mixReceiverAudio(), offline, socket-free.
add_executable(hl2_rx_mix_headroom_test tests/hl2_rx_mix_headroom_test.cpp)
target_include_directories(hl2_rx_mix_headroom_test PRIVATE src)
target_link_libraries(hl2_rx_mix_headroom_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_rx_mix_headroom_test COMMAND hl2_rx_mix_headroom_test)

add_executable(hl2_rxdsp_notch_audio_test tests/hl2_rxdsp_notch_audio_test.cpp)
target_include_directories(hl2_rxdsp_notch_audio_test PRIVATE src)
target_link_libraries(hl2_rxdsp_notch_audio_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_rxdsp_notch_audio_test COMMAND hl2_rxdsp_notch_audio_test)

# The HL2 receive channel's own NR (WDSP ANR) and auto notch (ANF), measured
# on the audio through the real Hl2RxDsp.
add_executable(hl2_rxdsp_channel_nr_anf_test tests/hl2_rxdsp_channel_nr_anf_test.cpp)
target_include_directories(hl2_rxdsp_channel_nr_anf_test PRIVATE src)
target_link_libraries(hl2_rxdsp_channel_nr_anf_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_rxdsp_channel_nr_anf_test COMMAND hl2_rxdsp_channel_nr_anf_test)

# After an HL2 receive filter-length change (CW to USB), a strong carrier 100 Hz
# below the passband stays at or below -80 dBc, the in-band onset is clean, the
# next plain restart uses the configured turn-on ramp again, the S-meter
# publishes no reading far below the steady level in either direction, and an
# unmute keeps the same carrier at or below -80 dBc.
add_executable(hl2_rxdsp_filter_change_leak_test tests/hl2_rxdsp_filter_change_leak_test.cpp)
target_include_directories(hl2_rxdsp_filter_change_leak_test PRIVATE src)
target_link_libraries(hl2_rxdsp_filter_change_leak_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_rxdsp_filter_change_leak_test COMMAND hl2_rxdsp_filter_change_leak_test)

# The HL2 receive panel is mono (L == R) in every mode, including AM/SAM under
# ANR or ANF, and stays so across a mode change and a rebuild.
add_executable(hl2_rxdsp_panel_mono_test tests/hl2_rxdsp_panel_mono_test.cpp)
target_include_directories(hl2_rxdsp_panel_mono_test PRIVATE src)
target_link_libraries(hl2_rxdsp_panel_mono_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_rxdsp_panel_mono_test COMMAND hl2_rxdsp_panel_mono_test)

# The ANAN receive panel is mono (L == R) in every mode, including AM/SAM under
# ANR, and stays so across a mode change and a rebuild (#7563). Offline.
add_executable(anan_rxdsp_panel_mono_test tests/anan_rxdsp_panel_mono_test.cpp)
target_include_directories(anan_rxdsp_panel_mono_test PRIVATE src)
target_link_libraries(anan_rxdsp_panel_mono_test PRIVATE aethercore Qt6::Core)
add_test(NAME anan_rxdsp_panel_mono_test COMMAND anan_rxdsp_panel_mono_test)

# After an ANAN unmute, a -30 dBFS carrier 100 Hz below the passband stays at or
# below -75 dBc (WdspUnmuteFade), and an in-band signal returns cleanly. Offline.
add_executable(anan_rxdsp_unmute_leak_test tests/anan_rxdsp_unmute_leak_test.cpp)
target_include_directories(anan_rxdsp_unmute_leak_test PRIVATE src)
target_link_libraries(anan_rxdsp_unmute_leak_test PRIVATE aethercore Qt6::Core)
add_test(NAME anan_rxdsp_unmute_leak_test COMMAND anan_rxdsp_unmute_leak_test)

add_executable(hl2_rxdsp_squelch_audio_test tests/hl2_rxdsp_squelch_audio_test.cpp)
target_include_directories(hl2_rxdsp_squelch_audio_test PRIVATE src)
target_link_libraries(hl2_rxdsp_squelch_audio_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_rxdsp_squelch_audio_test COMMAND hl2_rxdsp_squelch_audio_test)

# HL2 FM receive is bounded by WDSP's FM limiter, built or entered live, and
# the limiter flag leaves USB and AM output unchanged (#7222).
add_executable(hl2_rxdsp_fm_limiter_test tests/hl2_rxdsp_fm_limiter_test.cpp)
target_include_directories(hl2_rxdsp_fm_limiter_test PRIVATE src)
target_link_libraries(hl2_rxdsp_fm_limiter_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_rxdsp_fm_limiter_test COMMAND hl2_rxdsp_fm_limiter_test)

add_executable(hl2_rx_dsp_declaration_test tests/hl2_rx_dsp_declaration_test.cpp)
target_include_directories(hl2_rx_dsp_declaration_test PRIVATE src tests)
target_link_libraries(hl2_rx_dsp_declaration_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_rx_dsp_declaration_test COMMAND hl2_rx_dsp_declaration_test)

# Receive squelch from Hl2RxDsp to the WDSP channel: held before configure,
# moved by mode, kept across configure() and the asynchronous rebuild (#5678
# row 1.5), and re-pushed by an Hl2Backend LNA change (#6092). The
# stage/threshold maps and the audible gate are in wdsp_channel_test.
add_executable(hl2_rxdsp_squelch_test tests/hl2_rxdsp_squelch_test.cpp)
target_include_directories(hl2_rxdsp_squelch_test PRIVATE src)
target_link_libraries(hl2_rxdsp_squelch_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_rxdsp_squelch_test COMMAND hl2_rxdsp_squelch_test)

# HL2 host-side CW audio peaking filter and AGC-off level (G2 of the silent
# HL2 control map). A real Hl2RxDsp/WDSP channel, measured audio, no socket.
add_executable(hl2_apf_agc_off_test tests/hl2_apf_agc_off_test.cpp)
target_include_directories(hl2_apf_agc_off_test PRIVATE src tests)
target_link_libraries(hl2_apf_agc_off_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_apf_agc_off_test COMMAND hl2_apf_agc_off_test)

# The seam half: SliceModel's APF / AGC-off intents reach IRadioBackend through
# RadioModel's production receiver bindings, and Flex keeps its wire text.
# Socket-free: a recording backend, no DSP, no wire.
add_executable(slice_apf_agc_off_seam_test tests/slice_apf_agc_off_seam_test.cpp)
target_include_directories(slice_apf_agc_off_seam_test PRIVATE src tests)
target_link_libraries(slice_apf_agc_off_seam_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME slice_apf_agc_off_seam_test COMMAND slice_apf_agc_off_seam_test)

# AM/SAM come back from WDSP's envelope detector with the carrier as a DC
# pedestal; the blocker on the audio output must strip it without touching the
# modes that were already zero-mean, and without its corner creeping up into
# the audio band.
add_executable(hl2_am_dcblock_test tests/hl2_am_dcblock_test.cpp)
target_include_directories(hl2_am_dcblock_test PRIVATE src)
target_link_libraries(hl2_am_dcblock_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME hl2_am_dcblock_test COMMAND hl2_am_dcblock_test)

# Every non-`Ok` WdspChannel::ProcessResult used to be one unannotated
# `continue` in BOTH raw-IQ RX stages -- no log line, no counter, no signal --
# so a chain silent because WDSP was returning EngineError on every block was
# indistinguishable from one whose pipeline was still filling. Pins the
# classification of all six outcomes, that Underrun is counted apart from the
# four faults, and that the HL2 and ANAN call sites both reach the counter on
# every block. Drives real WDSP chains, hence aethercore.
add_executable(wdsp_process_tally_test tests/wdsp_process_tally_test.cpp)
target_include_directories(wdsp_process_tally_test PRIVATE src)
target_link_libraries(wdsp_process_tally_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME wdsp_process_tally_test COMMAND wdsp_process_tally_test)

# WdspSMeter.h -- the S-meter arithmetic both host-DSP receive stages and both
# publishers share: the settle window after the backend's own silence, the
# read cadence that keeps the reading rate at ~47/s whatever the input rate,
# and the publish-side attack/decay/tick. Pure header, clock injected, so the
# tick is pinned without waiting on one. No WDSP chain, no socket.
add_executable(wdsp_smeter_test tests/wdsp_smeter_test.cpp)
target_include_directories(wdsp_smeter_test PRIVATE src)
target_link_libraries(wdsp_smeter_test PRIVATE Qt6::Core)
add_test(NAME wdsp_smeter_test COMMAND wdsp_smeter_test)

# The RX DSP must demodulate at every IQ rate the operator can select by zooming.
add_executable(hl2_rxdsp_rate_test tests/hl2_rxdsp_rate_test.cpp)
target_include_directories(hl2_rxdsp_rate_test PRIVATE src)
target_link_libraries(hl2_rxdsp_rate_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME hl2_rxdsp_rate_test COMMAND hl2_rxdsp_rate_test)

# A rate-change rebuild runs off the owning thread now; what it CARRIES across
# the swap -- notches, noise blanker, shift, and any control verb that arrived
# mid-build -- is silent when it is lost.
add_executable(hl2_rxdsp_async_rebuild_test tests/hl2_rxdsp_async_rebuild_test.cpp)
target_include_directories(hl2_rxdsp_async_rebuild_test PRIVATE src)
target_link_libraries(hl2_rxdsp_async_rebuild_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME hl2_rxdsp_async_rebuild_test COMMAND hl2_rxdsp_async_rebuild_test)

# Socket-free injected receiver setup and link edge; no discovery/start or UDP.
# Holds I/O/build threads to check scheduling, stale completions across removal
# and reconstruction, and rollback of roles/meters. Uses isolated settings.
add_executable(hl2_pan_create_async_test tests/hl2_pan_create_async_test.cpp)
target_include_directories(hl2_pan_create_async_test PRIVATE src tests)
target_link_libraries(hl2_pan_create_async_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME hl2_pan_create_async_test COMMAND hl2_pan_create_async_test)

# What an HL2 remembers beyond the flat operating state: TUNE power per band,
# a chosen auto-RF-gain law and floor, each receiver's setpoints and the
# receiver set (#5777), and the notches. Injected link edge, no socket.
add_executable(hl2_session_memory_test tests/hl2_session_memory_test.cpp)
target_include_directories(hl2_session_memory_test PRIVATE src tests)
target_link_libraries(hl2_session_memory_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME hl2_session_memory_test COMMAND hl2_session_memory_test)

# RFC #5535 approved the automatic RF-gain loop ON THE CONDITION that it is
# visible -- the clipping AND the regulator's own action. This pins both, and
# pins the rule that stops the second from making the radio unusable with a
# screen reader. Pure functions of a struct: no widget, no socket, no clock.
add_executable(front_end_overload_presentation_test
    tests/front_end_overload_presentation_test.cpp)
target_include_directories(front_end_overload_presentation_test PRIVATE src)
target_link_libraries(front_end_overload_presentation_test PRIVATE Qt6::Core)
add_test(NAME front_end_overload_presentation_test
    COMMAND front_end_overload_presentation_test)

# The latch is the only rule the indicator widget owns that the pure
# presentation header cannot express, because it needs a clock.
add_executable(front_end_overload_indicator_test
    tests/front_end_overload_indicator_test.cpp
    src/gui/FrontEndOverloadIndicator.cpp)
target_include_directories(front_end_overload_indicator_test PRIVATE src)
target_link_libraries(front_end_overload_indicator_test
    PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
add_test(NAME front_end_overload_indicator_test
    COMMAND front_end_overload_indicator_test)
set_tests_properties(front_end_overload_indicator_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# WHICH RATE IS ON THE WIRE, as against the rate a crossing is attempting. A
# pan-bandwidth change moves the backend's own m_sampleRateHz optimistically and
# only writes the register when every chain has rebuilt, so for the length of a
# build the two disagree -- and reading the optimistic one made an overlapping
# crossing restore a rate the radio had never been commanded to. Header-only and
# socket-free: the end-to-end seam needs a MetisClient and a localhost peer.
add_executable(hl2_rate_commit_test tests/hl2_rate_commit_test.cpp)
target_include_directories(hl2_rate_commit_test PRIVATE src)
target_link_libraries(hl2_rate_commit_test PRIVATE Qt6::Core)
add_test(NAME hl2_rate_commit_test COMMAND hl2_rate_commit_test)

# The panadapter frame rate must follow the operator's slider, not the span
# (#4470). Wall-clock paced, so it lives in its own target.

add_executable(hl2_shift_test tests/hl2_shift_test.cpp)
target_include_directories(hl2_shift_test PRIVATE src)
target_link_libraries(hl2_shift_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME hl2_shift_test COMMAND hl2_shift_test)

# CW BFO geometry: the marker sits on the signal, the pitch comes from the
# detector's zero. Companion to hl2_shift_test — same synthetic-tone harness,
# one more offset in the chain.
add_executable(hl2_cw_bfo_test tests/hl2_cw_bfo_test.cpp)
target_include_directories(hl2_cw_bfo_test PRIVATE src)
target_link_libraries(hl2_cw_bfo_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME hl2_cw_bfo_test COMMAND hl2_cw_bfo_test)

# RTTY receive geometry (#8169): the backend's own mode, filter and shift pushes
# drive a real Hl2RxDsp; mark, space, a Mark change and 850 Hz shift are counted
# in its audio. Restore of RTTY and of a receiver's Mark and Shift as well.
add_executable(hl2_rtty_receive_test tests/hl2_rtty_receive_test.cpp)
target_include_directories(hl2_rtty_receive_test PRIVATE src tests)
target_link_libraries(hl2_rtty_receive_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME hl2_rtty_receive_test COMMAND hl2_rtty_receive_test)

add_executable(hl2_notch_seed_test tests/hl2_notch_seed_test.cpp)
target_include_directories(hl2_notch_seed_test PRIVATE src)
target_link_libraries(hl2_notch_seed_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME hl2_notch_seed_test COMMAND hl2_notch_seed_test)

# HL2 manual frequency calibration — simulates the gateware's own NCO arithmetic
# (radio.v freqcomp/M2/M3) on a deliberately wrong master clock, so the
# correction is checked against the hardware's behaviour rather than against its
# own algebra. Also pins the sign convention and the wire command banks.
add_executable(hl2_freq_cal_test tests/hl2_freq_cal_test.cpp)
target_include_directories(hl2_freq_cal_test PRIVATE src)
target_link_libraries(hl2_freq_cal_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_freq_cal_test COMMAND hl2_freq_cal_test)

# Calibration page Trim buttons — applied live while held, persisted exactly
# once on release. Pins the Qt auto-repeat property the split rests on (every
# repeat tick emits released()/clicked() with the button still DOWN), so a
# regression shows up as one failing assertion rather than as a settings file
# written eight times a second. Widgets only — no project sources.
add_executable(hl2_trim_autorepeat_test tests/hl2_trim_autorepeat_test.cpp)
target_link_libraries(hl2_trim_autorepeat_test PRIVATE Qt6::Core Qt6::Widgets Qt6::Test)
add_test(NAME hl2_trim_autorepeat_test COMMAND hl2_trim_autorepeat_test)
set_tests_properties(hl2_trim_autorepeat_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(wdsp_allocation_scope_test tests/wdsp_allocation_scope_test.cpp)
target_link_libraries(wdsp_allocation_scope_test PRIVATE aether_wdsp Threads::Threads)
add_test(NAME wdsp_allocation_scope_test COMMAND wdsp_allocation_scope_test)

add_executable(rtl_wfm_pipeline_test tests/rtl_wfm_pipeline_test.cpp)
target_include_directories(rtl_wfm_pipeline_test PRIVATE src)
target_link_libraries(rtl_wfm_pipeline_test PRIVATE aethercore Qt6::Core)
add_test(NAME rtl_wfm_pipeline_test COMMAND rtl_wfm_pipeline_test)
set_tests_properties(rtl_wfm_pipeline_test PROPERTIES TIMEOUT 120)

add_executable(rtl_receive_pipeline_test tests/rtl_receive_pipeline_test.cpp)
target_include_directories(rtl_receive_pipeline_test PRIVATE src)
target_link_libraries(rtl_receive_pipeline_test PRIVATE aethercore Qt6::Core)
add_test(NAME rtl_receive_pipeline_test COMMAND rtl_receive_pipeline_test)
set_tests_properties(rtl_receive_pipeline_test PROPERTIES TIMEOUT 45)

# Analytic modulated IQ through production extraction/WDSP; no USB or peer.
add_executable(rtl_am_sam_pipeline_test tests/rtl_am_sam_pipeline_test.cpp)
target_include_directories(rtl_am_sam_pipeline_test PRIVATE src)
target_link_libraries(rtl_am_sam_pipeline_test PRIVATE aethercore Qt6::Core)
add_test(NAME rtl_am_sam_pipeline_test COMMAND rtl_am_sam_pipeline_test)
set_tests_properties(rtl_am_sam_pipeline_test PROPERTIES TIMEOUT 180)

add_executable(rtl_ssb_cw_pipeline_test tests/rtl_ssb_cw_pipeline_test.cpp)
target_include_directories(rtl_ssb_cw_pipeline_test PRIVATE src)
target_link_libraries(rtl_ssb_cw_pipeline_test PRIVATE aethercore Qt6::Core)
add_test(NAME rtl_ssb_cw_pipeline_test COMMAND rtl_ssb_cw_pipeline_test)
set_tests_properties(rtl_ssb_cw_pipeline_test PROPERTIES TIMEOUT 180)

# Every RTL WDSP recipe is mono at the output panel (L == R): SSB, CW and
# AM/SAM under ANR or ANF, through the production pipeline (#7563). Offline.
add_executable(rtl_rx_panel_mono_test tests/rtl_rx_panel_mono_test.cpp)
target_include_directories(rtl_rx_panel_mono_test PRIVATE src)
target_link_libraries(rtl_rx_panel_mono_test PRIVATE aethercore Qt6::Core)
add_test(NAME rtl_rx_panel_mono_test COMMAND rtl_rx_panel_mono_test)
set_tests_properties(rtl_rx_panel_mono_test PROPERTIES TIMEOUT 180)
if(WIN32)
    # Settle polling and bounded channel-stop waits use the coarser Windows timer tick.
    set_tests_properties(rtl_am_sam_pipeline_test rtl_ssb_cw_pipeline_test
        rtl_rx_panel_mono_test PROPERTIES TIMEOUT 600)
endif()

add_executable(cw_mode_gate_test tests/cw_mode_gate_test.cpp)
target_include_directories(cw_mode_gate_test PRIVATE src)
target_link_libraries(cw_mode_gate_test PRIVATE Qt6::Core)
add_test(NAME cw_mode_gate_test COMMAND cw_mode_gate_test)

# Socket-free: CW practice sidetone through the production RadioModel key path
# with no transmit-capable backend.
add_executable(cw_practice_sidetone_test tests/cw_practice_sidetone_test.cpp)
target_include_directories(cw_practice_sidetone_test PRIVATE src tests)
target_link_libraries(cw_practice_sidetone_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME cw_practice_sidetone_test COMMAND cw_practice_sidetone_test)

# Socket-free production parser/seam/model and bridge dispatcher regression.
add_executable(flex_readonly_metadata_test tests/flex_readonly_metadata_test.cpp)
target_include_directories(flex_readonly_metadata_test PRIVATE src tests)
target_link_libraries(flex_readonly_metadata_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME flex_readonly_metadata_test COMMAND flex_readonly_metadata_test)
set_tests_properties(flex_readonly_metadata_test PROPERTIES TIMEOUT 30)

add_executable(flex_slice_mode_intent_test tests/flex_slice_mode_intent_test.cpp)
target_include_directories(flex_slice_mode_intent_test PRIVATE src tests)
target_link_libraries(flex_slice_mode_intent_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME flex_slice_mode_intent_test COMMAND flex_slice_mode_intent_test)
set_tests_properties(flex_slice_mode_intent_test PROPERTIES TIMEOUT 30)
add_executable(rtl_fm_audio_test tests/rtl_fm_audio_test.cpp)
target_link_libraries(rtl_fm_audio_test PRIVATE aethercore)
add_test(NAME rtl_fm_audio_test COMMAND rtl_fm_audio_test)
set_tests_properties(rtl_fm_audio_test PROPERTIES TIMEOUT 90)
add_executable(rtl_dc_audio_test tests/rtl_dc_audio_test.cpp)
target_link_libraries(rtl_dc_audio_test PRIVATE aethercore)
add_test(NAME rtl_dc_audio_test COMMAND rtl_dc_audio_test)
set_tests_properties(rtl_dc_audio_test PROPERTIES TIMEOUT 180)
add_executable(rtl_squelch_test tests/rtl_squelch_test.cpp)
target_include_directories(rtl_squelch_test PRIVATE src)
add_test(NAME rtl_squelch_test COMMAND rtl_squelch_test)

add_executable(rtl_audio_mixer_test tests/rtl_audio_mixer_test.cpp
    src/core/backends/rtl/RtlAudioMixer.cpp)
target_include_directories(rtl_audio_mixer_test PRIVATE src)
add_test(NAME rtl_audio_mixer_test COMMAND rtl_audio_mixer_test)

# Generated IQ, no USB or socket peer; also built with RTL disabled.
add_executable(rtl_rf_extractor_test tests/rtl_rf_extractor_test.cpp
    src/core/backends/rtl/RtlRfExtractor.cpp src/core/SharedCapturePolicy.cpp $<TARGET_OBJECTS:aether_test_resampler>)
target_include_directories(rtl_rf_extractor_test PRIVATE src third_party/r8brain)
target_link_libraries(rtl_rf_extractor_test PRIVATE Qt6::Core)
add_test(NAME rtl_rf_extractor_test COMMAND rtl_rf_extractor_test)

if(AETHER_BACKEND_RTL)
    # Real model/worker; injected USB and generated callbacks, no socket peer.
    add_executable(rtl_model_acceptance_test tests/rtl_model_acceptance_test.cpp)
    target_include_directories(rtl_model_acceptance_test PRIVATE src tests)
    target_link_libraries(rtl_model_acceptance_test PRIVATE aethercore Qt6::Core)
    add_test(NAME rtl_model_acceptance_test COMMAND rtl_model_acceptance_test)
    # Each waitFor allows 30 s; this leaves room for a stuck backend to print
    # its FAILs and the failure count instead of dying as a bare Timeout.
    set_tests_properties(rtl_model_acceptance_test PROPERTIES TIMEOUT 300)

    # Inject the C API into the private adapter; no USB, sockets or driver load.
    add_executable(rtl_usb_controls_test tests/rtl_usb_controls_test.cpp
        src/core/backends/rtl/RtlCaptureTransaction.cpp src/core/SharedCapturePolicy.cpp)
    target_include_directories(rtl_usb_controls_test PRIVATE src
        $<TARGET_PROPERTY:${RTLSDR_TARGET},INTERFACE_INCLUDE_DIRECTORIES>
        $<TARGET_PROPERTY:${RTL_FFTW3F_TARGET},INTERFACE_INCLUDE_DIRECTORIES>)
    target_link_libraries(rtl_usb_controls_test PRIVATE Qt6::Core)
    add_test(NAME rtl_usb_controls_test COMMAND rtl_usb_controls_test)

    # rtl_tcp framing, control and read loop over an injected link; no sockets.
    add_executable(rtl_tcp_device_test tests/rtl_tcp_device_test.cpp)
    target_include_directories(rtl_tcp_device_test PRIVATE src)
    target_link_libraries(rtl_tcp_device_test PRIVATE aethercore Qt6::Core Qt6::Network)
    add_test(NAME rtl_tcp_device_test COMMAND rtl_tcp_device_test)
    set_tests_properties(rtl_tcp_device_test PROPERTIES TIMEOUT 30)

    add_executable(rtl_runtime_settings_test tests/rtl_runtime_settings_test.cpp)
    target_include_directories(rtl_runtime_settings_test PRIVATE src tests)
    target_link_libraries(rtl_runtime_settings_test PRIVATE aethercore Qt6::Core)
    add_test(NAME rtl_runtime_settings_test COMMAND rtl_runtime_settings_test)

    # Injected device operations and real adoption/persistence; no sockets or USB.
    add_executable(rtl_device_controls_test tests/rtl_device_controls_test.cpp)
    target_include_directories(rtl_device_controls_test PRIVATE src tests)
    target_link_libraries(rtl_device_controls_test PRIVATE aethercore Qt6::Core)
    add_test(NAME rtl_device_controls_test COMMAND rtl_device_controls_test)

    # Injected device operations; no sockets, USB enumeration or RF.
    add_executable(rtl_capture_worker_test tests/rtl_capture_worker_test.cpp)
    target_include_directories(rtl_capture_worker_test PRIVATE src tests)
    target_link_libraries(rtl_capture_worker_test PRIVATE aethercore Qt6::Core Qt6::Test)
    add_test(NAME rtl_capture_worker_test COMMAND rtl_capture_worker_test)
    # Allow the saturation and readback checks to reach their own deadlines.
    set_tests_properties(rtl_capture_worker_test PROPERTIES TIMEOUT 60)
    # The same binary with every injected USB callback 30 ms slow: a fast
    # device thread is no longer something a check can assume by accident.
    # 30 ms is where the old fixed-count block feeding first broke the
    # DC-correction check, which is how it failed under TSan (#6202).
    add_test(NAME rtl_capture_worker_slow_device_test COMMAND rtl_capture_worker_test)
    set_tests_properties(rtl_capture_worker_slow_device_test PROPERTIES
        TIMEOUT 60 ENVIRONMENT "AETHER_TEST_RTL_CALLBACK_DELAY_MS=30")

    # Independent AX25/Bell202 CU8 fixture through actual RTL worker and model.
    # USB device operations are injected; no sockets, USB enumeration or RF.
    add_executable(rtl_aprs_receive_test tests/rtl_aprs_receive_test.cpp)
    target_include_directories(rtl_aprs_receive_test PRIVATE src tests)
    target_link_libraries(rtl_aprs_receive_test PRIVATE aethercore Qt6::Core)
    add_test(NAME rtl_aprs_receive_test COMMAND rtl_aprs_receive_test)
    set_tests_properties(rtl_aprs_receive_test PROPERTIES TIMEOUT 60)

    # Generated IQ only: genuine resolution, continuity, gain and detector independence.
    add_executable(rtl_spectrum_resolution_test tests/rtl_spectrum_resolution_test.cpp)
    target_include_directories(rtl_spectrum_resolution_test PRIVATE src)
    target_link_libraries(rtl_spectrum_resolution_test PRIVATE aethercore Qt6::Core)
    add_test(NAME rtl_spectrum_resolution_test COMMAND rtl_spectrum_resolution_test)
    set_tests_properties(rtl_spectrum_resolution_test PROPERTIES TIMEOUT 30)

    # Generated IQ through the real averaging seam; no sockets or USB.
    add_executable(rtl_spectrum_averaging_test tests/rtl_spectrum_averaging_test.cpp)
    target_include_directories(rtl_spectrum_averaging_test PRIVATE src tests)
    target_link_libraries(rtl_spectrum_averaging_test PRIVATE aethercore Qt6::Core)
    add_test(NAME rtl_spectrum_averaging_test COMMAND rtl_spectrum_averaging_test)
    set_tests_properties(rtl_spectrum_averaging_test PROPERTIES TIMEOUT 30)

    # Socket-free RTL-SDR backend seam, DSP, and discovery contract.
    add_executable(rtl_backend_test tests/rtl_backend_test.cpp)
    target_include_directories(rtl_backend_test PRIVATE src tests)
    target_link_libraries(rtl_backend_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
    add_test(NAME rtl_backend_test COMMAND rtl_backend_test)
endif()

# HL2 receiver churn — add/close receivers against a LIVE EP6 stream. The only
# test that puts the m_rx reshape and the I/O-thread fan-out in contention, which
# is what lets the weekly TSan job (.github/workflows/sanitizers.yml) exercise the
# ordering that keeps them apart: Hl2Backend::publishIoDsps() hands the sample
# path its own copy (m_ioDsps) and blocks until the I/O thread has taken it, so
# the reshape never mutates a container a fan-out is walking. (There is no
# fenceIo() — an earlier draft named one and this comment outlived it.)
# It stays out of the default graph and is enabled explicitly by both weekly
# sanitizer lanes — TSan for the race, ASan for the sequential use-after-free
# — until a socket-free concurrency harness replaces the fake EP6 peer.
option(AETHER_ENABLE_HL2_RECEIVER_CHURN_TEST
       "Build the fake-EP6 receiver churn test for sanitizer runs" OFF)
if(AETHER_ENABLE_HL2_RECEIVER_CHURN_TEST)
    add_executable(hl2_receiver_churn_test tests/hl2_receiver_churn_test.cpp)
    target_include_directories(hl2_receiver_churn_test PRIVATE src tests)
    target_link_libraries(hl2_receiver_churn_test
        PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
    add_test(NAME hl2_receiver_churn_test COMMAND hl2_receiver_churn_test)
endif()

# HL2 connect re-entrancy — a connect or a disconnect landing while the WDSP
# chains are still opening. Needs no radio; see the file header.
add_executable(hl2_connect_reentrancy_test tests/hl2_connect_reentrancy_test.cpp)
target_include_directories(hl2_connect_reentrancy_test PRIVATE src tests)
target_link_libraries(hl2_connect_reentrancy_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME hl2_connect_reentrancy_test COMMAND hl2_connect_reentrancy_test)

# HL2 per-receiver S-meter lifetime — the meter a receiver declares as its chain
# opens must go when the chain does. Drives a real MeterModel over the backend's
# own meterDefined/meterRemoved, so the assertions are consumer lookups rather
# than call spies. Needs no radio, and adds no fake peer — but it drives the real
# connect flow, and the socket start at the end of finishDspSetup() BINDS A UDP
# SOCKET LOCALLY whether or not anything answers, same as the
# hl2_connect_reentrancy_test sibling says in its own header. Packets go to
# TEST-NET-1 (192.0.2.0/24), which is reserved for documentation and routes
# nowhere. See the file header.
add_executable(hl2_slice_meter_lifecycle_test tests/hl2_slice_meter_lifecycle_test.cpp)
target_include_directories(hl2_slice_meter_lifecycle_test PRIVATE src tests)
target_link_libraries(hl2_slice_meter_lifecycle_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME hl2_slice_meter_lifecycle_test COMMAND hl2_slice_meter_lifecycle_test)

# The HL2 companion-board (AK4951) microphone as a transmit source (#7869):
# the EP6 mic word for numRx 1..4, the 96/192/384 kHz sample-and-hold undone,
# a 1 kHz tone at a known level through decode -> 48 -> 24 kHz -> TX DSP input,
# and the PC/MIC choice with and without the codec. Socket-free.
add_executable(hl2_codec_mic_test tests/hl2_codec_mic_test.cpp)
target_include_directories(hl2_codec_mic_test PRIVATE src tests)
target_link_libraries(hl2_codec_mic_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME hl2_codec_mic_test COMMAND hl2_codec_mic_test)

# HL2 backend seam on a default-constructed backend: capabilities, link edges,
# span policy, CW hang ownership, tune drive and its health rows, notch ids,
# FFT AVG reaching an injected receiver chain. Binds nothing: link edges are MetisClient's own signals emitted in-process.
add_executable(hl2_backend_seam_test tests/hl2_backend_seam_test.cpp)
target_include_directories(hl2_backend_seam_test PRIVATE src tests)
target_link_libraries(hl2_backend_seam_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME hl2_backend_seam_test COMMAND hl2_backend_seam_test)

# What a connect seeds (remembered span) and forgets (notches). Binds nothing:
# boardMaxRx skips discovery and an immediate disconnect supersedes the start.
add_executable(hl2_backend_session_scope_test tests/hl2_backend_session_scope_test.cpp)
target_include_directories(hl2_backend_session_scope_test PRIVATE src tests)
target_link_libraries(hl2_backend_session_scope_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME hl2_backend_session_scope_test COMMAND hl2_backend_session_scope_test)

# MetisClient transport counters, gap rounding and link edges through the
# packet-sink seam. No start(), no bind.
add_executable(hl2_metis_link_counters_test tests/hl2_metis_link_counters_test.cpp)
target_include_directories(hl2_metis_link_counters_test PRIVATE src)
target_link_libraries(hl2_metis_link_counters_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME hl2_metis_link_counters_test COMMAND hl2_metis_link_counters_test)

# A session to a peer on this host binds an address its replies pass
# MetisClient's sender filter from: loopback for hpsdrsim at 127.0.0.1, the
# target itself for one of this host's own IPv4 addresses (#7477). Other targets
# keep the reported route, or the IPv4 wildcard. No socket: an interface
# listing only.
add_executable(hl2_sim_loopback_bind_test tests/hl2_sim_loopback_bind_test.cpp)
target_include_directories(hl2_sim_loopback_bind_test PRIVATE src)
target_link_libraries(hl2_sim_loopback_bind_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_sim_loopback_bind_test COMMAND hl2_sim_loopback_bind_test)

# HL2 linkStats seam, backend half: the publish cadence and liveness. No socket.
add_executable(hl2_link_stats_seam_test tests/hl2_link_stats_seam_test.cpp)
target_include_directories(hl2_link_stats_seam_test PRIVATE src tests)
target_link_libraries(hl2_link_stats_seam_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME hl2_link_stats_seam_test COMMAND hl2_link_stats_seam_test)

# HL2 linkStats seam, RadioModel half: the readouts and absent-vs-zero
# predicates, driven by the backend's seam signals. No socket.
add_executable(hl2_link_stats_model_seam_test tests/hl2_link_stats_model_seam_test.cpp)
target_include_directories(hl2_link_stats_model_seam_test PRIVATE src tests)
target_link_libraries(hl2_link_stats_model_seam_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME hl2_link_stats_model_seam_test COMMAND hl2_link_stats_model_seam_test)

# The adaptive throttle on a local-shaping backend: each cap is announced
# before its synchronous echo, so the lift restores the operator's rates.
add_executable(adaptive_throttle_echo_order_test tests/adaptive_throttle_echo_order_test.cpp)
target_include_directories(adaptive_throttle_echo_order_test PRIVATE src tests)
target_link_libraries(adaptive_throttle_echo_order_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME adaptive_throttle_echo_order_test COMMAND adaptive_throttle_echo_order_test)

add_executable(client_eq_test
    tests/client_eq_test.cpp
    src/core/ClientEq.cpp
)
target_include_directories(client_eq_test PRIVATE src)
add_test(NAME client_eq_test COMMAND client_eq_test)

# Fractional-octave smoothing — exercises the static helper on
# ClientEqCurveWidget with no live widget required.
add_executable(client_eq_smoothing_test
    tests/client_eq_smoothing_test.cpp
    src/gui/ClientEqCurveWidget.cpp
    src/core/ClientEq.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(client_eq_smoothing_test PRIVATE src)
target_link_libraries(client_eq_smoothing_test PRIVATE Qt6::Widgets)
set_target_properties(client_eq_smoothing_test PROPERTIES AUTOMOC ON)
add_test(NAME client_eq_smoothing_test COMMAND client_eq_smoothing_test)
set_tests_properties(client_eq_smoothing_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=2")

# ClientFinalLimiter, the look-ahead brickwall at the end of the TX chain: no
# sample above the ceiling at any look-ahead without the safety clip, the delay
# and reported latency are the look-ahead, the gain ramps instead of stepping,
# and a look-ahead or enable change fades the delay tap. Standalone DSP.
add_executable(client_final_limiter_test
    tests/client_final_limiter_test.cpp
    src/core/ClientFinalLimiter.cpp
)
target_include_directories(client_final_limiter_test PRIVATE src)
target_link_libraries(client_final_limiter_test PRIVATE Qt6::Core)
add_test(NAME client_final_limiter_test COMMAND client_final_limiter_test)

add_executable(client_comp_test
    tests/client_comp_test.cpp
    src/core/ClientComp.cpp
    src/core/ClientPhaseRotator.cpp
)
target_include_directories(client_comp_test PRIVATE src)
add_test(NAME client_comp_test COMMAND client_comp_test)

add_executable(slice_label_test
    tests/slice_label_test.cpp
    $<TARGET_OBJECTS:aether_test_slice_label>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(slice_label_test PRIVATE src)
target_link_libraries(slice_label_test PRIVATE Qt6::Gui)
add_test(NAME slice_label_test COMMAND slice_label_test)

add_executable(pan_slice_title_test
    tests/pan_slice_title_test.cpp
)
target_include_directories(pan_slice_title_test PRIVATE src)
target_link_libraries(pan_slice_title_test PRIVATE Qt6::Core)
add_test(NAME pan_slice_title_test COMMAND pan_slice_title_test)

add_executable(vfo_display_defaults_test
    tests/vfo_display_defaults_test.cpp
    src/gui/VfoDisplayDefaults.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(vfo_display_defaults_test PRIVATE src tests)
target_link_libraries(vfo_display_defaults_test PRIVATE Qt6::Core)
add_test(NAME vfo_display_defaults_test COMMAND vfo_display_defaults_test)

add_executable(vfo_flag_placement_test
    tests/vfo_flag_placement_test.cpp
)
target_include_directories(vfo_flag_placement_test PRIVATE src)
target_link_libraries(vfo_flag_placement_test PRIVATE Qt6::Widgets)
add_test(NAME vfo_flag_placement_test COMMAND vfo_flag_placement_test)

add_executable(slice_tone_cues_test
    tests/slice_tone_cues_test.cpp
)
target_include_directories(slice_tone_cues_test PRIVATE src)
target_link_libraries(slice_tone_cues_test PRIVATE Qt6::Core)
add_test(NAME slice_tone_cues_test COMMAND slice_tone_cues_test)

add_executable(mac_cursor_compat_test
    tests/mac_cursor_compat_test.cpp
)
target_include_directories(mac_cursor_compat_test PRIVATE src)
target_link_libraries(mac_cursor_compat_test PRIVATE Qt6::Core)
add_test(NAME mac_cursor_compat_test COMMAND mac_cursor_compat_test)

add_executable(slice_model_letter_test
    tests/slice_model_letter_test.cpp
)
target_include_directories(slice_model_letter_test PRIVATE src)
target_link_libraries(slice_model_letter_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME slice_model_letter_test COMMAND slice_model_letter_test)

# Per-slice manual squelch memory (#3326 follow-up, #4592) — guards against
# the cross-slice leak reopening via a caller that forgets to keep the live
# level and the manual memory in sync, or an Auto-mode echo overwriting it.
add_executable(slice_model_squelch_memory_test
    tests/slice_model_squelch_memory_test.cpp
    $<TARGET_OBJECTS:aether_test_slice_model>
    $<TARGET_OBJECTS:aether_test_digital_voice_mode_registry>
)
target_include_directories(slice_model_squelch_memory_test PRIVATE src)
target_link_libraries(slice_model_squelch_memory_test PRIVATE Qt6::Core Qt6::Test)
add_test(NAME slice_model_squelch_memory_test COMMAND slice_model_squelch_memory_test)

# #6552 option C: the squelch gate reporter's rate limit and SliceModel taking
# SliceDelta::squelchGate. Socket-free; the WDSP readback is in wdsp_channel_test.
add_executable(squelch_gate_test
    tests/squelch_gate_test.cpp
    $<TARGET_OBJECTS:aether_test_slice_model>
    $<TARGET_OBJECTS:aether_test_digital_voice_mode_registry>
)
target_include_directories(squelch_gate_test PRIVATE src)
target_link_libraries(squelch_gate_test PRIVATE Qt6::Core Qt6::Test)
add_test(NAME squelch_gate_test COMMAND squelch_gate_test)

# Split audio memory (#2242) — the parsing rules for the one stored SplitAudio
# object (the has*/value distinction, the version gate, clamping), the
# recorder's carry-forward and RX-pan restore across repeated splits, and the
# Monitor TX hold's mute ownership, the last two instantiated over production
# SliceModel. Socket-free: a SliceModel with no connection sends nothing.
add_executable(split_audio_profile_test
    tests/split_audio_profile_test.cpp
    src/gui/SplitAudioProfile.cpp
    $<TARGET_OBJECTS:aether_test_slice_model>
    $<TARGET_OBJECTS:aether_test_digital_voice_mode_registry>
)
target_include_directories(split_audio_profile_test PRIVATE src)
target_link_libraries(split_audio_profile_test PRIVATE Qt6::Core)
add_test(NAME split_audio_profile_test COMMAND split_audio_profile_test)
set_tests_properties(split_audio_profile_test PROPERTIES TIMEOUT 30)

# Split QSY settings and observation policy. SliceModel exercises the
# radio-status-only path and local tune echo matching without a socket.
# Persistence children share a private disk profile; they are not radio peers.
# A narrow source pin covers the otherwise unreachable MainWindow SWAP wiring.
add_executable(split_qsy_settings_test
    tests/split_qsy_settings_test.cpp
    $<TARGET_OBJECTS:aether_test_slice_model>
    $<TARGET_OBJECTS:aether_test_digital_voice_mode_registry>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(split_qsy_settings_test PRIVATE src tests)
target_compile_definitions(split_qsy_settings_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(split_qsy_settings_test PRIVATE Qt6::Core)
add_test(NAME split_qsy_settings_test COMMAND split_qsy_settings_test)
set_tests_properties(split_qsy_settings_test PROPERTIES TIMEOUT 30)

# SPLIT on a radio with one receiver per pan, the HL2 (#7669): the entry policy,
# plus a source pin on the MainWindow wiring no test target links. No radio.
add_executable(split_entry_policy_test tests/split_entry_policy_test.cpp)
target_include_directories(split_entry_policy_test PRIVATE src)
target_link_libraries(split_entry_policy_test PRIVATE Qt6::Core)
target_compile_definitions(split_entry_policy_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME split_entry_policy_test COMMAND split_entry_policy_test)

# Which slices are a split pair: a requested one, never two slices that happen
# to share a pan. Includes a source pin on the badge click handlers. No radio.
add_executable(split_pairs_test tests/split_pairs_test.cpp)
target_include_directories(split_pairs_test PRIVATE src)
target_link_libraries(split_pairs_test PRIVATE Qt6::Core)
target_compile_definitions(split_pairs_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME split_pairs_test COMMAND split_pairs_test)

add_executable(midi_toggle_target_test tests/midi_toggle_target_test.cpp)
target_include_directories(midi_toggle_target_test PRIVATE src)
target_link_libraries(midi_toggle_target_test PRIVATE Qt6::Core)
target_compile_definitions(midi_toggle_target_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME midi_toggle_target_test COMMAND midi_toggle_target_test)

# The mode-filter width -> passband rule, moved out of VfoWidget; each clause
# pins a specific radio behavior.
add_executable(mode_filter_presets_test
    tests/mode_filter_presets_test.cpp
    src/gui/ModeFilterPresets.cpp
    src/core/DigitalVoiceModeRegistry.cpp
)
target_include_directories(mode_filter_presets_test PRIVATE src)
target_link_libraries(mode_filter_presets_test PRIVATE Qt6::Core Qt6::Gui Qt6::Test)
if(ENABLE_RADE_V2)
    # The registry lists RAD2 only with this, and the RAD2 presets need it.
    target_compile_definitions(mode_filter_presets_test PRIVATE AETHER_ENABLE_RADE_V2)
endif()
add_test(NAME mode_filter_presets_test COMMAND mode_filter_presets_test)

add_executable(aether_tx_profiles_test
    tests/aether_tx_profiles_test.cpp
)
target_include_directories(aether_tx_profiles_test PRIVATE src)
target_link_libraries(aether_tx_profiles_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME aether_tx_profiles_test COMMAND aether_tx_profiles_test)

add_executable(aether_rx_profiles_test
    tests/aether_rx_profiles_test.cpp
)
target_include_directories(aether_rx_profiles_test PRIVATE src)
target_link_libraries(aether_rx_profiles_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME aether_rx_profiles_test COMMAND aether_rx_profiles_test)

add_executable(rx_chain_runner_test
    tests/rx_chain_runner_test.cpp
)
target_include_directories(rx_chain_runner_test PRIVATE src)
target_link_libraries(rx_chain_runner_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME rx_chain_runner_test COMMAND rx_chain_runner_test)

add_executable(rx_stage_reorder_test
    tests/rx_stage_reorder_test.cpp
)
target_include_directories(rx_stage_reorder_test PRIVATE src)
target_link_libraries(rx_stage_reorder_test PRIVATE Qt6::Core Qt6::Test)
add_test(NAME rx_stage_reorder_test COMMAND rx_stage_reorder_test)

add_executable(compact_metrics_test
    tests/compact_metrics_test.cpp
    src/gui/CompactMetrics.cpp
)
target_include_directories(compact_metrics_test PRIVATE src)
target_link_libraries(compact_metrics_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
add_test(NAME compact_metrics_test COMMAND compact_metrics_test)
set_tests_properties(compact_metrics_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# ModemChrome::colour() resolves a token through ThemeManager, so the test
# needs the theming stack behind it — same set theme_manager_test links.
add_executable(modem_chrome_test
    tests/modem_chrome_test.cpp
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(modem_chrome_test PRIVATE src)
target_link_libraries(modem_chrome_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
add_test(NAME modem_chrome_test COMMAND modem_chrome_test)
set_tests_properties(modem_chrome_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(stage_tab_bar_drag_test
    tests/stage_tab_bar_drag_test.cpp
    src/gui/StageTabBar.cpp
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
)
target_include_directories(stage_tab_bar_drag_test PRIVATE src)
target_link_libraries(stage_tab_bar_drag_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
add_test(NAME stage_tab_bar_drag_test COMMAND stage_tab_bar_drag_test)
set_tests_properties(stage_tab_bar_drag_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(aethertx_control_accessibility_test
    tests/aethertx_control_accessibility_test.cpp
    src/gui/ClientCompKnob.cpp
    src/gui/ClientCompLimiterButton.cpp
    src/gui/ClientCompMeter.cpp
    src/gui/ClientCompThresholdFader.cpp
    src/gui/ClientLevelMeter.cpp
    src/gui/OutputView.cpp
    src/gui/StageControls.cpp
    src/gui/LightCombo.cpp
    src/gui/StageLight.cpp
    src/gui/StageView.cpp
    src/gui/ClientEqCurveWidget.cpp
    src/gui/ClientEqParamRow.cpp
    src/gui/EditorFramelessTitleBar.cpp
    src/gui/StripFinalOutputPanel.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(aethertx_control_accessibility_test PRIVATE src)
target_link_libraries(aethertx_control_accessibility_test PRIVATE aethercore Qt6::Widgets Qt6::Test)
add_test(NAME aethertx_control_accessibility_test COMMAND aethertx_control_accessibility_test)
set_tests_properties(aethertx_control_accessibility_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(comp_makeup_fader_test
    tests/comp_makeup_fader_test.cpp
    src/gui/ClientCompMeter.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
)
target_include_directories(comp_makeup_fader_test PRIVATE src)
target_link_libraries(comp_makeup_fader_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
add_test(NAME comp_makeup_fader_test COMMAND comp_makeup_fader_test)
set_tests_properties(comp_makeup_fader_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# ThemeManager — RFC #3076 Phase 1.  Verifies the built-in default-dark
# theme loads from Qt resources, scalar tokens resolve, missing tokens
# don't crash, and the stylesheet template resolver substitutes correctly.
add_executable(theme_manager_test
    tests/theme_manager_test.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(theme_manager_test PRIVATE src)
target_link_libraries(theme_manager_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
add_test(NAME theme_manager_test COMMAND theme_manager_test)
set_tests_properties(theme_manager_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# CanonWindow (RFC #6226): the title-bar-less window falls back to the manual
# move when startSystemMove() is unavailable, and closes on QKeySequence::Close.
add_executable(canon_window_test
    tests/canon_window_test.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(canon_window_test PRIVATE src)
target_link_libraries(canon_window_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
set_target_properties(canon_window_test PROPERTIES AUTOMOC ON)
add_test(NAME canon_window_test COMMAND canon_window_test)
set_tests_properties(canon_window_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Callsign Lookup on CanonWindow (RFC #6226), built like AetherRX and AetherTX:
# a frameless workspace window in the canon scope that restores the old
# dialog's geometry. Socket-free: no lookup is started.
add_executable(callsign_lookup_dialog_test
    tests/callsign_lookup_dialog_test.cpp
    src/gui/CallsignLookupDialog.cpp
    src/gui/CallsignCard.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(callsign_lookup_dialog_test PRIVATE src tests)
target_link_libraries(callsign_lookup_dialog_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Test)
set_target_properties(callsign_lookup_dialog_test PROPERTIES AUTOMOC ON)
add_test(NAME callsign_lookup_dialog_test COMMAND callsign_lookup_dialog_test)
set_tests_properties(callsign_lookup_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# HF Propagation Dashboard: the NASA SDO credit and its layout, the keyboard
# solar image, unclipped wrapped text and readable text in both themes.
# Socket-free: built with FetchOnOpen::No, so it issues no request.
add_executable(prop_dashboard_dialog_test
    tests/prop_dashboard_dialog_test.cpp
    src/gui/PropDashboardDialog.cpp
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(prop_dashboard_dialog_test PRIVATE src tests)
target_link_libraries(prop_dashboard_dialog_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Test)
set_target_properties(prop_dashboard_dialog_test PROPERTIES AUTOMOC ON)
add_test(NAME prop_dashboard_dialog_test COMMAND prop_dashboard_dialog_test)
set_tests_properties(prop_dashboard_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Radio Health on CanonWindow (#7027): a frameless workspace in the canon
# scope that keeps its old geometry key and polls only while shown. No radio
# model: the window is built with none.
add_executable(radio_health_dialog_test
    tests/radio_health_dialog_test.cpp
    src/gui/RadioHealthDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(radio_health_dialog_test PRIVATE src tests)
target_link_libraries(radio_health_dialog_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
set_target_properties(radio_health_dialog_test PROPERTIES AUTOMOC ON)
add_test(NAME radio_health_dialog_test COMMAND radio_health_dialog_test)
set_tests_properties(radio_health_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 60)

# What's New on CanonWindow (#7045): canon colours for the rich-text notes in
# each theme, a canon Find prompt, and every close path. Socket-free: the
# GitHub fetch is switched off through WhatsNewDialogTestAccess.
add_executable(whats_new_dialog_test
    tests/whats_new_dialog_test.cpp
    src/gui/WhatsNewDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(whats_new_dialog_test PRIVATE src tests)
target_link_libraries(whats_new_dialog_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Test)
set_target_properties(whats_new_dialog_test PROPERTIES AUTOMOC ON)
add_test(NAME whats_new_dialog_test COMMAND whats_new_dialog_test)
set_tests_properties(whats_new_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 90)

# Import/Export Profiles on CanonWindow (#7032): the "transfer still running"
# question guards Esc, Ctrl+W and the corner close alike, and the import
# confirmation defaults to Cancel. Socket-free: transfers are only marked busy.
add_executable(profile_import_export_dialog_test
    tests/profile_import_export_dialog_test.cpp
    src/gui/ProfileImportExportDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(profile_import_export_dialog_test PRIVATE src tests)
target_link_libraries(profile_import_export_dialog_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Test)
set_target_properties(profile_import_export_dialog_test PROPERTIES AUTOMOC ON)
add_test(NAME profile_import_export_dialog_test COMMAND profile_import_export_dialog_test)
set_tests_properties(profile_import_export_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 90)

# MIDI Controller Mapping on CanonWindow (#7040): a canon workspace whose
# manual editor is a canon dialog, whose shared-source question defaults to
# Cancel, and whose every close path cancels a waiting Learn. No port opened.
add_executable(midi_mapping_dialog_test
    tests/midi_mapping_dialog_test.cpp
    src/gui/MidiMappingDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(midi_mapping_dialog_test PRIVATE src tests)
target_link_libraries(midi_mapping_dialog_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
set_target_properties(midi_mapping_dialog_test PROPERTIES AUTOMOC ON)
add_test(NAME midi_mapping_dialog_test COMMAND midi_mapping_dialog_test)
set_tests_properties(midi_mapping_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 90)

# Support & Diagnostics on CanonWindow (#7051): no layout warnings, a plain
# selectable log path, every close path and a legible floor. No radio, no
# sockets: the window only reads the log file.
add_executable(support_dialog_test
    tests/support_dialog_test.cpp
    src/gui/SupportDialog.cpp
    src/gui/IssueReportDialog.cpp
    src/gui/ResetSettingsPrompts.cpp
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(support_dialog_test PRIVATE src tests)
target_link_libraries(support_dialog_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Test)
set_target_properties(support_dialog_test PROPERTIES AUTOMOC ON)
add_test(NAME support_dialog_test COMMAND support_dialog_test)
set_tests_properties(support_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 90)

# File an Issue (#8076): opening it leaves the clipboard alone and makes no
# bundle, an AI button keeps it open, and Submit reuses one bundle. The browser,
# the bundle and the radio are stand-ins.
add_executable(issue_report_dialog_test
    tests/issue_report_dialog_test.cpp
    src/gui/IssueReportDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(issue_report_dialog_test PRIVATE src tests)
target_link_libraries(issue_report_dialog_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
set_target_properties(issue_report_dialog_test PROPERTIES AUTOMOC ON)
add_test(NAME issue_report_dialog_test COMMAND issue_report_dialog_test)
set_tests_properties(issue_report_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 90)

# Theme Editor on CanonWindow (#7057): canon chrome while every token row
# still shows the edited theme, canon name prompts, every close path, and the
# old geometry key.
add_executable(theme_editor_dialog_test
    tests/theme_editor_dialog_test.cpp
    src/gui/ThemeEditorDialog.cpp
    src/gui/TokenEditorWidget.cpp
    src/gui/ThemeInspector.cpp
    src/gui/GradientEditorDialog.cpp
    src/gui/CompactColorPicker.cpp
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(theme_editor_dialog_test PRIVATE src tests)
target_link_libraries(theme_editor_dialog_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
set_target_properties(theme_editor_dialog_test PROPERTIES AUTOMOC ON)
add_test(NAME theme_editor_dialog_test COMMAND theme_editor_dialog_test)
set_tests_properties(theme_editor_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 90)

# The CTR2 window (FirmwareInstallDialog): with only another kind of
# controller selected it shows the relay alone, and its height follows the
# CTR2-Max part as it hides and shows. Socket-free: device lists injected, no
# HID device opened, catalogs pointed at a missing local file.
add_executable(firmware_install_dialog_test
    tests/firmware_install_dialog_test.cpp
    src/gui/FirmwareInstallDialog.cpp
    src/gui/Ctr2ProxyPanel.cpp
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(firmware_install_dialog_test PRIVATE src tests)
target_link_libraries(firmware_install_dialog_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Test)
set_target_properties(firmware_install_dialog_test PROPERTIES AUTOMOC ON)
add_test(NAME firmware_install_dialog_test COMMAND firmware_install_dialog_test)
set_tests_properties(firmware_install_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# MQTT Settings on CanonWindow: the fields' right-click menus keep a canon
# panel. Socket-free; the dialog is never accepted, so no broker connection.
add_executable(mqtt_settings_dialog_test
    tests/mqtt_settings_dialog_test.cpp
    src/gui/MqttSettingsDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(mqtt_settings_dialog_test PRIVATE src tests)
target_link_libraries(mqtt_settings_dialog_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Test)
set_target_properties(mqtt_settings_dialog_test PROPERTIES AUTOMOC ON)
add_test(NAME mqtt_settings_dialog_test COMMAND mqtt_settings_dialog_test)
set_tests_properties(mqtt_settings_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# MqttApplet lazy keychain reads, and MqttSettingsDialog's password save, with
# an in-memory QtKeychain double; no OS vault or broker socket. Pins zero
# keychain reads on disabled/fresh startup, and a Save that never deletes or
# rewrites a stored password the dialog has not loaded.
add_executable(mqtt_applet_lazy_keychain_test
    tests/mqtt_applet_lazy_keychain_test.cpp
    tests/fakes/qt6keychain/keychain.h
    src/gui/MqttApplet.cpp
    src/gui/MqttSettingsDialog.cpp
    src/core/MqttSettings.cpp
    src/core/MqttAntennaAlias.cpp
    src/core/MqttClient.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(mqtt_applet_lazy_keychain_test BEFORE PRIVATE tests/fakes src tests)
target_compile_definitions(mqtt_applet_lazy_keychain_test PRIVATE HAVE_KEYCHAIN)
target_link_libraries(mqtt_applet_lazy_keychain_test PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Test)
set_target_properties(mqtt_applet_lazy_keychain_test PROPERTIES AUTOMOC ON)
add_test(NAME mqtt_applet_lazy_keychain_test COMMAND mqtt_applet_lazy_keychain_test)
set_tests_properties(mqtt_applet_lazy_keychain_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Compile MqttClient with MQTT enabled and TLS absent against a recording
# libmosquitto double. No network or broker is needed to check the downgrade.
add_executable(mqtt_client_no_tls_test
    tests/mqtt_client_no_tls_test.cpp
    src/core/MqttClient.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(mqtt_client_no_tls_test PRIVATE src tests third_party/mosquitto/include)
target_compile_definitions(mqtt_client_no_tls_test PRIVATE HAVE_MQTT LIBMOSQUITTO_STATIC)
target_link_libraries(mqtt_client_no_tls_test PRIVATE Qt6::Core Qt6::Test Threads::Threads)
set_target_properties(mqtt_client_no_tls_test PROPERTIES AUTOMOC ON)
add_test(NAME mqtt_client_no_tls_test COMMAND mqtt_client_no_tls_test)

# CanonMessageBox (RFC #6226): the canon question box reports the button
# clicked, and none when it is closed instead.
add_executable(canon_message_box_test
    tests/canon_message_box_test.cpp
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(canon_message_box_test PRIVATE src)
target_link_libraries(canon_message_box_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
set_target_properties(canon_message_box_test PROPERTIES AUTOMOC ON)
add_test(NAME canon_message_box_test COMMAND canon_message_box_test)
set_tests_properties(canon_message_box_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Reset Settings' prompts (RFC #6226): Return, Escape and the corner button
# cancel the destructive confirmation; only Yes confirms. Socket-free; nothing
# is removed.
add_executable(reset_settings_prompts_test
    tests/reset_settings_prompts_test.cpp
    src/gui/ResetSettingsPrompts.cpp
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(reset_settings_prompts_test PRIVATE src tests)
target_link_libraries(reset_settings_prompts_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
set_target_properties(reset_settings_prompts_test PROPERTIES AUTOMOC ON)
add_test(NAME reset_settings_prompts_test COMMAND reset_settings_prompts_test)
set_tests_properties(reset_settings_prompts_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

# The shortcut editor as a CanonWindow dialog: its scope, and questions that
# change nothing unless their accepting button is clicked.
add_executable(shortcut_dialog_test
    tests/shortcut_dialog_test.cpp
    src/gui/ShortcutDialog.cpp
    src/gui/KeyboardMapWidget.cpp
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_shortcut_manager>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(shortcut_dialog_test PRIVATE src)
target_link_libraries(shortcut_dialog_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
set_target_properties(shortcut_dialog_test PROPERTIES AUTOMOC ON)
add_test(NAME shortcut_dialog_test COMMAND shortcut_dialog_test)
set_tests_properties(shortcut_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# CanonApplet, CanonPan and CanonCanvas (RFC #6226): the canon ground with
# square corners inside the main window; the close button only requests.
add_executable(canon_surface_test
    tests/canon_surface_test.cpp
    src/gui/CanonSurface.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(canon_surface_test PRIVATE src)
target_link_libraries(canon_surface_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
set_target_properties(canon_surface_test PROPERTIES AUTOMOC ON)
add_test(NAME canon_surface_test COMMAND canon_surface_test)
set_tests_properties(canon_surface_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The panadapter's canon header (#6386): input on the title, grip and button
# strip stays in the header, the empty middle reaches the spectrum, and the
# dBm arrow row stays inside a short FFT area.
add_executable(panadapter_header_test
    tests/panadapter_header_test.cpp
    src/gui/PanadapterHeader.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(panadapter_header_test PRIVATE src)
target_link_libraries(panadapter_header_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
add_test(NAME panadapter_header_test COMMAND panadapter_header_test)
set_tests_properties(panadapter_header_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Compiled-in theme seed (#3184).  DELIBERATELY has no aether_test_resources:
# with the theme resource linked, the ThemeManager constructor loads Default
# Dark straight after seeding and the JSON hides whatever the seed actually
# contains — which is how nine seed tokens drifted unnoticed for months.
# Without it, the seed IS the rendered palette and every token is assertable
# through the public API.  Adding the resource here would silently turn this
# into a second, weaker copy of theme_manager_test; the test asserts
# availableThemes() is empty so that mistake fails loudly instead.
add_executable(theme_seed_test
    tests/theme_seed_test.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(theme_seed_test PRIVATE src)
target_link_libraries(theme_seed_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
add_test(NAME theme_seed_test COMMAND theme_seed_test)
set_tests_properties(theme_seed_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Panadapter overlay collapse semantics for owner-managed status cards (#4387):
# a collapse must shrink the card, survive owner re-assertion, and never make
# the indicator disappear while its condition still holds.
add_executable(panadapter_message_overlay_test
    tests/panadapter_message_overlay_test.cpp
    src/gui/PanadapterMessageOverlay.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(panadapter_message_overlay_test PRIVATE src)
target_link_libraries(panadapter_message_overlay_test PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
add_test(NAME panadapter_message_overlay_test COMMAND panadapter_message_overlay_test)
set_tests_properties(panadapter_message_overlay_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Selection is drawn from the palette on flat themes (follow-up to #6312): the
# Customize Button Bar lists are rendered, and src/ is scanned for selected-item
# rules on the accent.
add_executable(favorites_picker_selection_test
    tests/favorites_picker_selection_test.cpp
    src/gui/FavoritesPickerDialog.cpp
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(favorites_picker_selection_test PRIVATE src tests)
target_compile_definitions(favorites_picker_selection_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(favorites_picker_selection_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets
)
set_target_properties(favorites_picker_selection_test PROPERTIES AUTOMOC ON)
add_test(NAME favorites_picker_selection_test COMMAND favorites_picker_selection_test)
set_tests_properties(favorites_picker_selection_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Settings Browser guardrails the automation bridge cannot drive (no
# double-click or key-injection verb), against the real dialog (RFC #4603).
add_executable(settings_browser_dialog_test
    tests/settings_browser_dialog_test.cpp
    src/gui/SettingsBrowserDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    src/gui/FramelessMessageBox.cpp
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(settings_browser_dialog_test PRIVATE src tests)
target_link_libraries(settings_browser_dialog_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Test
)
set_target_properties(settings_browser_dialog_test PROPERTIES AUTOMOC ON)
add_test(NAME settings_browser_dialog COMMAND settings_browser_dialog_test)
set_tests_properties(settings_browser_dialog PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 90)

# `AetherSDR --config` (SettingsCli) against an isolated settings profile:
# what set refuses, what unset removes, and what features/export withhold.
add_executable(settings_cli_test tests/settings_cli_test.cpp)
target_include_directories(settings_cli_test PRIVATE src tests)
target_link_libraries(settings_cli_test PRIVATE aethercore Qt6::Core)
add_test(NAME settings_cli COMMAND settings_cli_test)

# AppSettings persistence safety. Each scenario is a separate process because
# AppSettings is a process-wide singleton and load state must not leak between
# cases.
add_executable(app_settings_safety_test
    tests/app_settings_safety_test.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    # format instead of a copy of it (Qt6::Network/AUTOMOC are for its QObject
    # + QUdpSocket; the test only calls its static helpers).
    src/core/backends/hl2/Hl2Discovery.cpp
    src/core/backends/hl2/MetisProtocol.cpp
    # Hl2Discovery logs on lcDiscovery, which LogManager defines.
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
set_target_properties(app_settings_safety_test PROPERTIES AUTOMOC ON)
target_include_directories(app_settings_safety_test PRIVATE src)
target_link_libraries(app_settings_safety_test PRIVATE Qt6::Core Qt6::Network)
foreach(APP_SETTINGS_SCENARIO
        save-before-load
        xml-import-parity
        first-run
        isolated-legacy-import
        explicit-profile-outside-test-mode
        explicit-profile-path-isolation
        database-file-permissions
        xml-import-tmp-promotion
        xml-import-bak-fallback
        xml-artifacts-unusable
        no-reimport
        xml-changed-notice
        credential-exodus
        credential-scrub-migrated
        corrupt-db-restore-backup
        corrupt-db-reimport-xml
        locked-db-fails-closed
        readonly-db-fails-closed
        readonly-db-with-backup-fails-closed
        unavailable-integrity-check
        filesystem-failure-fails-closed
        integrity-report-restores-backup
        preserve-keeps-bytes-and-mode
        reopen-does-not-write
        newer-schema-readonly
        dirty-row-save
        display-slice-depth-default
        display-pan-menu-state
        nickname-key-roundtrip
        browser-api
        gui-client-lock-reused-pid
        gui-client-lock-live-holder)
    add_test(
        NAME app_settings_safety_${APP_SETTINGS_SCENARIO}
        COMMAND app_settings_safety_test ${APP_SETTINGS_SCENARIO})
endforeach()
set_tests_properties(
    app_settings_safety_readonly-db-fails-closed
    app_settings_safety_readonly-db-with-backup-fails-closed
    app_settings_safety_preserve-keeps-bytes-and-mode
    PROPERTIES SKIP_RETURN_CODE 77)

# HL2 discovery's log lines (#6285 item 3): failed bind, no usable interface,
# a run of unanswered sweeps, each once per occurrence. Socket-free: drives
# DiscoveryNotices and captures the real aether.discovery category.
add_executable(hl2_discovery_logging_test
    tests/hl2_discovery_logging_test.cpp
    src/core/backends/hl2/Hl2Discovery.cpp
    src/core/backends/hl2/MetisProtocol.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
set_target_properties(hl2_discovery_logging_test PROPERTIES AUTOMOC ON)
target_include_directories(hl2_discovery_logging_test PRIVATE src)
target_link_libraries(hl2_discovery_logging_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME hl2_discovery_logging_test COMMAND hl2_discovery_logging_test)

# A directed discovery target finds an HL2 a broadcast cannot reach (aetherd
# --hl2-address): the target filter, socket-free.
add_executable(hl2_directed_discovery_test
    tests/hl2_directed_discovery_test.cpp
    src/core/backends/hl2/Hl2Discovery.cpp
    src/core/backends/hl2/MetisProtocol.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
set_target_properties(hl2_directed_discovery_test PROPERTIES AUTOMOC ON)
target_include_directories(hl2_directed_discovery_test PRIVATE src)
target_link_libraries(hl2_directed_discovery_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME hl2_directed_discovery_test COMMAND hl2_directed_discovery_test)

add_executable(nr2_settings_model_test
    tests/nr2_settings_model_test.cpp
    src/models/Nr2SettingsModel.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(nr2_settings_model_test PRIVATE src tests)
target_link_libraries(nr2_settings_model_test PRIVATE Qt6::Core Qt6::Test)
set_target_properties(nr2_settings_model_test PROPERTIES AUTOMOC ON)
add_test(NAME nr2_settings_model_test COMMAND nr2_settings_model_test)

# #3821: a focused replacement for the retired spectral_nr_test coverage.
# The pure DSP rows prove a warm reset retains the converged noise estimate,
# flushes stale overlap-add audio, and bounds a post-TX AGC level step. The
# AudioEngine row drives the production raw-interlock edge and verifies through
# bridge-visible diagnostics that it performs only the warm reset. Socket-free:
# no audio device, radio transport, listener, peer process, or transmission.
add_executable(nr2_tx_rx_reset_test tests/nr2_tx_rx_reset_test.cpp)
target_include_directories(nr2_tx_rx_reset_test PRIVATE src tests)
target_link_libraries(nr2_tx_rx_reset_test PRIVATE aethercore Qt6::Core)
add_test(NAME nr2_tx_rx_reset_test COMMAND nr2_tx_rx_reset_test)

# #5443: residual level during a continuous receiver gain change, with no reset.
add_executable(nr2_continuous_agc_test tests/nr2_continuous_agc_test.cpp)
target_link_libraries(nr2_continuous_agc_test PRIVATE aethercore Qt6::Core)
add_test(NAME nr2_continuous_agc_test COMMAND nr2_continuous_agc_test)
set_tests_properties(nr2_continuous_agc_test PROPERTIES TIMEOUT 40)

add_executable(rn2_settings_model_test
    tests/rn2_settings_model_test.cpp
    src/models/Rn2SettingsModel.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(rn2_settings_model_test PRIVATE src tests)
target_link_libraries(rn2_settings_model_test PRIVATE Qt6::Core Qt6::Test)
set_target_properties(rn2_settings_model_test PROPERTIES AUTOMOC ON)
add_test(NAME rn2_settings_model_test COMMAND rn2_settings_model_test)

set_tests_properties(app_settings_safety_explicit-profile-path-isolation
    PROPERTIES SKIP_RETURN_CODE 77)

add_executable(panadapter_model_rx_antenna_test
    tests/panadapter_model_rx_antenna_test.cpp
    src/core/backends/flex/FlexDisplayStatus.cpp
    src/models/PanadapterModel.cpp
    src/core/PerfTelemetry.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(panadapter_model_rx_antenna_test PRIVATE src)
target_link_libraries(panadapter_model_rx_antenna_test PRIVATE Qt6::Core Qt6::Test)
add_test(NAME panadapter_model_rx_antenna_test COMMAND panadapter_model_rx_antenna_test)

# The real SpectrumWidget currently belongs to the desktop executable. Keep
# this socket-free gesture lane opt-in; no GUI-library refactor or extra full
# desktop compilation in the default test graph is needed for this regression.
option(AETHER_BUILD_SPECTRUM_GESTURE_TEST "Build real SpectrumWidget gesture regression" OFF)
if(AETHER_BUILD_SPECTRUM_GESTURE_TEST)
    # Optional desktop sources (MIDI, FreeDV, device dialogs, shader resources)
    # are appended to AetherSDR after GUI_SOURCES is declared. Mirror its final
    # source set so the test uses the same configured desktop implementation.
    get_target_property(_spectrum_gesture_sources AetherSDR SOURCES)
    list(REMOVE_ITEM _spectrum_gesture_sources src/main.cpp)
    # Manual --flex-squelch-bridge-fixture starts the app's own QLocalServer
    # and discovery listener with injected normalized state, never a radio peer.
    # spectrum_confirmed_geometry_test's registered CTest paths stay socket-free.
    add_executable(spectrum_confirmed_geometry_test
        tests/spectrum_confirmed_geometry_test.cpp ${_spectrum_gesture_sources})
    target_include_directories(spectrum_confirmed_geometry_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,INCLUDE_DIRECTORIES>)
    target_compile_definitions(spectrum_confirmed_geometry_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,COMPILE_DEFINITIONS>)
    target_compile_options(spectrum_confirmed_geometry_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,COMPILE_OPTIONS>)
    target_link_libraries(spectrum_confirmed_geometry_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,LINK_LIBRARIES>)
    add_test(NAME spectrum_confirmed_geometry_test COMMAND spectrum_confirmed_geometry_test)
    set_tests_properties(spectrum_confirmed_geometry_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;AETHER_AUTOMATION_NO_TX=1")
    # Same binary at a Retina device pixel ratio: pins the Flex pan xpixels cap.
    add_test(NAME spectrum_pan_pixels_retina_test
        COMMAND spectrum_confirmed_geometry_test --pan-pixels-retina)
    set_tests_properties(spectrum_pan_pixels_retina_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=2;AETHER_AUTOMATION_NO_TX=1")
    # Same binary: `get tracedebug <pan> bins` refuses across pan/zoom (#5806).
    add_test(NAME spectrum_trace_bins_widget_test
        COMMAND spectrum_confirmed_geometry_test --trace-bins)
    set_tests_properties(spectrum_trace_bins_widget_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;AETHER_AUTOMATION_NO_TX=1")

    # #7314: the CW decoder's Sens follows it to another pan.
    add_executable(cw_sens_pan_move_test
        tests/cw_sens_pan_move_test.cpp ${_spectrum_gesture_sources})
    target_include_directories(cw_sens_pan_move_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,INCLUDE_DIRECTORIES>)
    target_compile_definitions(cw_sens_pan_move_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,COMPILE_DEFINITIONS>)
    target_compile_options(cw_sens_pan_move_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,COMPILE_OPTIONS>)
    target_link_libraries(cw_sens_pan_move_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,LINK_LIBRARIES>)
    add_test(NAME cw_sens_pan_move_test COMMAND cw_sens_pan_move_test)
    set_tests_properties(cw_sens_pan_move_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;AETHER_AUTOMATION_NO_TX=1")

    # #5204: the TX waterfall mask must follow the TX slice's filter even when
    # the radio's echo lands mid-drag. Its own executable rather than another
    # mode of the gesture binary: that one links RtlSdrBackend unconditionally,
    # so it cannot build where librtlsdr is absent. This one needs only the
    # desktop GUI sources. Socket: it builds a real MainWindow, which binds the
    # app's own discovery listener on UDP 4992 (ShareAddress). It never
    # connects, and a refused bind only schedules a retry, so the result never
    # waits on it.
    add_executable(tx_waterfall_mask_filter_drag_test
        tests/tx_waterfall_mask_filter_drag_test.cpp ${_spectrum_gesture_sources})
    target_include_directories(tx_waterfall_mask_filter_drag_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,INCLUDE_DIRECTORIES>)
    target_compile_definitions(tx_waterfall_mask_filter_drag_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,COMPILE_DEFINITIONS>)
    target_compile_options(tx_waterfall_mask_filter_drag_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,COMPILE_OPTIONS>)
    target_link_libraries(tx_waterfall_mask_filter_drag_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,LINK_LIBRARIES>)
    add_test(NAME tx_waterfall_mask_filter_drag_test
        COMMAND tx_waterfall_mask_filter_drag_test)
    set_tests_properties(tx_waterfall_mask_filter_drag_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;AETHER_AUTOMATION_NO_TX=1")

    add_executable(smartlink_startup_autoconnect_test
        tests/smartlink_startup_autoconnect_test.cpp ${_spectrum_gesture_sources})
    target_include_directories(smartlink_startup_autoconnect_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,INCLUDE_DIRECTORIES>)
    target_compile_definitions(smartlink_startup_autoconnect_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,COMPILE_DEFINITIONS>)
    target_compile_options(smartlink_startup_autoconnect_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,COMPILE_OPTIONS>)
    target_link_libraries(smartlink_startup_autoconnect_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,LINK_LIBRARIES>)
    add_test(NAME smartlink_startup_autoconnect_test
        COMMAND smartlink_startup_autoconnect_test)
    set_tests_properties(smartlink_startup_autoconnect_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;AETHER_AUTOMATION_NO_TX=1")

    add_executable(aether_dsp_selection_persistence_test
        tests/aether_dsp_selection_persistence_test.cpp ${_spectrum_gesture_sources})
    target_include_directories(aether_dsp_selection_persistence_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,INCLUDE_DIRECTORIES>)
    target_compile_definitions(aether_dsp_selection_persistence_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,COMPILE_DEFINITIONS>)
    target_compile_options(aether_dsp_selection_persistence_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,COMPILE_OPTIONS>)
    target_link_libraries(aether_dsp_selection_persistence_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,LINK_LIBRARIES> Qt6::Test)
    add_test(NAME aether_dsp_selection_persistence_test
        COMMAND aether_dsp_selection_persistence_test)
    set_tests_properties(aether_dsp_selection_persistence_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;AETHER_AUTOMATION_NO_TX=1"
        TIMEOUT 180)

    # Lock view on a real SpectrumWidget: locked gestures change nothing, a
    # dragged slice stops at the hold window. Its own executable for the same
    # reason as above (no librtlsdr needed). Socket-free: no MainWindow.
    add_executable(pan_view_lock_widget_test
        tests/pan_view_lock_widget_test.cpp ${_spectrum_gesture_sources})
    target_include_directories(pan_view_lock_widget_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,INCLUDE_DIRECTORIES>)
    target_compile_definitions(pan_view_lock_widget_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,COMPILE_DEFINITIONS>)
    target_compile_options(pan_view_lock_widget_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,COMPILE_OPTIONS>)
    target_link_libraries(pan_view_lock_widget_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,LINK_LIBRARIES>)
    add_test(NAME pan_view_lock_widget_test COMMAND pan_view_lock_widget_test)
    set_tests_properties(pan_view_lock_widget_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;AETHER_AUTOMATION_NO_TX=1")

    # Display > Scrollback on a real SpectrumWidget (#8077): the toggle restarts
    # every stream, Off maps 16-bit rows, 3D keeps no history.
    add_executable(waterfall_scrollback_widget_test
        tests/waterfall_scrollback_widget_test.cpp ${_spectrum_gesture_sources})
    target_include_directories(waterfall_scrollback_widget_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,INCLUDE_DIRECTORIES>)
    target_compile_definitions(waterfall_scrollback_widget_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,COMPILE_DEFINITIONS>)
    target_compile_options(waterfall_scrollback_widget_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,COMPILE_OPTIONS>)
    target_link_libraries(waterfall_scrollback_widget_test PRIVATE
        $<TARGET_PROPERTY:AetherSDR,LINK_LIBRARIES>)
    add_test(NAME waterfall_scrollback_widget_test COMMAND waterfall_scrollback_widget_test)
    set_tests_properties(waterfall_scrollback_widget_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;AETHER_AUTOMATION_NO_TX=1")

    # Real widget without sockets. Reads QRhi-only layer flags.
    if(AETHER_GPU_SPECTRUM)
        add_executable(overlay_layers_widget_test
            tests/overlay_layers_widget_test.cpp ${_spectrum_gesture_sources})
        target_include_directories(overlay_layers_widget_test PRIVATE
            $<TARGET_PROPERTY:AetherSDR,INCLUDE_DIRECTORIES>)
        target_compile_definitions(overlay_layers_widget_test PRIVATE
            $<TARGET_PROPERTY:AetherSDR,COMPILE_DEFINITIONS>)
        target_compile_options(overlay_layers_widget_test PRIVATE
            $<TARGET_PROPERTY:AetherSDR,COMPILE_OPTIONS>)
        target_link_libraries(overlay_layers_widget_test PRIVATE
            $<TARGET_PROPERTY:AetherSDR,LINK_LIBRARIES>)
        add_test(NAME overlay_layers_widget_test COMMAND overlay_layers_widget_test)
        set_tests_properties(overlay_layers_widget_test PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;AETHER_AUTOMATION_NO_TX=1")
    endif()
endif()

# SpectrumTraceBins (header-only): the `get tracedebug <pan> bins` reply (#5806).
add_executable(spectrum_trace_bins_test tests/spectrum_trace_bins_test.cpp)
target_include_directories(spectrum_trace_bins_test PRIVATE src)
target_link_libraries(spectrum_trace_bins_test PRIVATE Qt6::Core)
add_test(NAME spectrum_trace_bins_test COMMAND spectrum_trace_bins_test)

add_executable(pan_frame_guard_test tests/pan_frame_guard_test.cpp)
target_include_directories(pan_frame_guard_test PRIVATE src)
target_link_libraries(pan_frame_guard_test PRIVATE aethercore Qt6::Core)
add_test(NAME pan_frame_guard_test COMMAND pan_frame_guard_test)

add_executable(packet_loss_concealment_test
    tests/packet_loss_concealment_test.cpp
    src/core/PacketLossConcealment.cpp
)
target_include_directories(packet_loss_concealment_test PRIVATE src)
target_link_libraries(packet_loss_concealment_test PRIVATE Qt6::Core)
add_test(NAME packet_loss_concealment_test COMMAND packet_loss_concealment_test)

add_executable(model_capabilities_test
    tests/model_capabilities_test.cpp
    src/models/ModelCapabilities.cpp
)
target_include_directories(model_capabilities_test PRIVATE src)
target_link_libraries(model_capabilities_test PRIVATE Qt6::Core)
add_test(NAME model_capabilities_test COMMAND model_capabilities_test)

# Waterfall Black Level mode arithmetic (#4606) — header-only pure logic.
add_executable(auto_black_mode_test tests/auto_black_mode_test.cpp)
target_include_directories(auto_black_mode_test PRIVATE src)
add_test(NAME auto_black_mode_test COMMAND auto_black_mode_test)

# Manual waterfall Black Level on a dBm row — header-only pure logic, no Qt.
# AETHER_SOURCE_DIR because the last block reads SpectrumWidget.cpp as text:
# the widget links into no test, so that block pins how the call is written.
add_executable(waterfall_manual_black_test tests/waterfall_manual_black_test.cpp)
target_include_directories(waterfall_manual_black_test PRIVATE src)
target_compile_definitions(waterfall_manual_black_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME waterfall_manual_black_test COMMAND waterfall_manual_black_test)

# Waterfall rate <-> row cadence mapping (#4606) — header-only pure logic.
add_executable(waterfall_rate_test tests/waterfall_rate_test.cpp)
target_include_directories(waterfall_rate_test PRIVATE src)
add_test(NAME waterfall_rate_test COMMAND waterfall_rate_test)

# Adaptive-throttle display-status echo gate (#4261) — header-only pure logic.
add_executable(display_status_gate_test tests/display_status_gate_test.cpp)
target_include_directories(display_status_gate_test PRIVATE src)
add_test(NAME display_status_gate_test COMMAND display_status_gate_test)

# Band changes awaiting their reply, during which the adaptive throttle
# neither restores nor caps the pan (#6791).
add_executable(pan_band_transition_test tests/pan_band_transition_test.cpp)
target_include_directories(pan_band_transition_test PRIVATE src)
target_link_libraries(pan_band_transition_test PRIVATE Qt6::Core)
add_test(NAME pan_band_transition_test COMMAND pan_band_transition_test)

add_executable(whats_new_links_test tests/whats_new_links_test.cpp)
target_include_directories(whats_new_links_test PRIVATE src)
target_link_libraries(whats_new_links_test PRIVATE Qt6::Core)
add_test(NAME whats_new_links_test COMMAND whats_new_links_test)

# Slippy-map cylindrical-world math plus QGraphicsView camera constraints.
# Drives a real QGVMap, so it needs the offscreen platform; never touches the
# tile network.
add_executable(map_wrap_test tests/map_wrap_test.cpp)
target_link_libraries(map_wrap_test PRIVATE
    qgeoview
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Network
)
add_test(NAME map_wrap_test COMMAND map_wrap_test)
set_tests_properties(map_wrap_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Reply lifecycle accounting uses injected HTTP replies; no sockets are opened.
add_executable(map_tile_reply_test tests/map_tile_reply_test.cpp)
target_link_libraries(map_tile_reply_test PRIVATE
    qgeoview Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Test)
add_test(NAME map_tile_reply_test COMMAND map_tile_reply_test)
set_tests_properties(map_tile_reply_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 10)

# QGeoView image attachment must avoid HiDPI CPU-cache thrash on GL viewports.
# No network, visible window, or GL context; tests real item cache selection.
add_executable(map_image_cache_test tests/map_image_cache_test.cpp)
target_link_libraries(map_image_cache_test PRIVATE
    qgeoview Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::OpenGLWidgets)
add_test(NAME map_image_cache_test COMMAND map_image_cache_test)
set_tests_properties(map_image_cache_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Display-only colour remapping and reversible live-tile styling; no sockets.
add_executable(dark_basemap_test tests/dark_basemap_test.cpp)
target_include_directories(dark_basemap_test PRIVATE src)
target_link_libraries(dark_basemap_test PRIVATE
    qgeoview Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network)
add_test(NAME dark_basemap_test COMMAND dark_basemap_test)
set_tests_properties(dark_basemap_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 10)

# Injected HTTP replies and virtual time: no sockets, provider traffic or minute-long waits.
add_executable(map_provider_retry_test tests/map_provider_retry_test.cpp
    src/gui/map/MapProviderNetworkAccessManager.cpp $<TARGET_OBJECTS:aether_test_network_diagnostics>)
target_include_directories(map_provider_retry_test PRIVATE src)
target_link_libraries(map_provider_retry_test PRIVATE Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME map_provider_retry_test COMMAND map_provider_retry_test)
set_tests_properties(map_provider_retry_test PROPERTIES TIMEOUT 30)

# Injected public HTTP replies; this test binds no sockets and contacts no provider.
add_executable(city_lights_source_test tests/city_lights_source_test.cpp
    src/gui/map/MapProviderNetworkAccessManager.cpp
    $<TARGET_OBJECTS:aether_test_network_diagnostics>
    src/gui/map/CityLightsSource.cpp)
target_include_directories(city_lights_source_test PRIVATE src)
target_link_libraries(city_lights_source_test PRIVATE
    Qt6::Core Qt6::Gui Qt6::Network Qt6::Concurrent Qt6::Test)
add_test(NAME city_lights_source_test COMMAND city_lights_source_test)
set_tests_properties(city_lights_source_test PROPERTIES TIMEOUT 30)

# NOAA radar URL generation is bounded, canonical across wrapped world copies,
# and fixed to the public HTTPS host. This test is pure and never uses network.
add_executable(weather_radar_source_test
    tests/weather_radar_source_test.cpp
    src/gui/map/WeatherRadarSource.cpp)
target_include_directories(weather_radar_source_test PRIVATE src)
target_link_libraries(weather_radar_source_test PRIVATE Qt6::Core)
add_test(NAME weather_radar_source_test COMMAND weather_radar_source_test)

# Radar native-GL placement must agree with Qt's basemap pixels at every DPR.
# Socket-free QImage/QPainter oracle; exercises pan, zoom and viewport offsets.
add_executable(weather_radar_placement_test tests/weather_radar_placement_test.cpp)
target_include_directories(weather_radar_placement_test PRIVATE src)
target_link_libraries(weather_radar_placement_test PRIVATE Qt6::Core Qt6::Gui)
add_test(NAME weather_radar_placement_test COMMAND weather_radar_placement_test)

# Real QGeoView/radar-item repeat and frame replacement. No provider or socket.
# Runs on offscreen raster; native GL coverage is checked via the app bridge.
add_executable(weather_radar_wrap_render_test
    tests/weather_radar_wrap_render_test.cpp
    src/gui/map/WeatherRadarPlaybackItem.cpp)
target_include_directories(weather_radar_wrap_render_test PRIVATE src)
target_link_libraries(weather_radar_wrap_render_test PRIVATE
    qgeoview Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::OpenGL Qt6::OpenGLWidgets)
add_test(NAME weather_radar_wrap_render_test COMMAND weather_radar_wrap_render_test)
set_tests_properties(weather_radar_wrap_render_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# #5443: deliver only the completed render jobs on an offscreen map.
add_executable(map_live_update_test
    tests/map_live_update_test.cpp
    src/gui/map/MapMarkerBatchItem.cpp
    src/gui/map/MapPathBatchItem.cpp
    src/gui/map/MapTerminatorItem.cpp)
target_include_directories(map_live_update_test PRIVATE src tests)
target_link_libraries(map_live_update_test PRIVATE aethercore qgeoview
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Concurrent Qt6::Test)
add_test(NAME map_live_update_test COMMAND map_live_update_test)
set_tests_properties(map_live_update_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 20)

# Production playback controller + injected QNetworkReply delivery (NO sockets).
# Proves delayed/out-of-order downloads, view cache reuse, and retained geometry.
qt_add_resources(RADAR_TEST_RESOURCES resources/radar.qrc)
add_executable(weather_radar_loading_test
    ${RADAR_TEST_RESOURCES}
    tests/weather_radar_loading_test.cpp
    src/gui/map/MapProviderNetworkAccessManager.cpp
    src/gui/map/CityLightsItem.cpp
    src/gui/map/CityLightsSource.cpp
    src/gui/map/OperaRadarNetwork.cpp
    src/gui/map/LibreRadarNetwork.cpp
    src/gui/map/RegionalRadarComposite.cpp
    src/gui/map/WeatherRadarController.cpp
    src/gui/map/WeatherRadarLegend.cpp
    src/gui/map/MapDisplayWidget.cpp src/gui/map/MapView.cpp src/gui/map/GlobeMapView.cpp
    src/gui/map/MapMarkerBatchItem.cpp src/gui/map/MapMarkerItem.cpp
    src/gui/map/MapPathBatchItem.cpp src/gui/map/MapTerminatorItem.cpp
    src/gui/map/PathForecastPathItem.cpp src/gui/map/PathForecastRoute.cpp
    src/gui/map/WeatherRadarSource.cpp src/gui/map/WeatherRadarTileLayer.cpp
    src/gui/map/WeatherRadarPlaybackItem.cpp)
target_include_directories(weather_radar_loading_test PRIVATE src)
target_link_libraries(weather_radar_loading_test PRIVATE aethercore qgeoview
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Concurrent Qt6::Test
    Qt6::OpenGL Qt6::OpenGLWidgets)
# QtTest runs every data row of the selected method. Give each independent
# asynchronous loading scenario its own ceiling and verify the method inventory.
set(_weather_radar_loading_cases
        coverageTooltipClearsWhenLeavingOrDisabling
        playbackCoverageRemainsPinnedDuringRebuffer
        globeCoverageMovesWithRenderedSurface
        globeAdmitsNativeRegionalLiveTiles
        globePlaybackOverviewKeepsFullAtlasResolution
        regionalCompositeKeepsIndependentCoverage
        providerIdentitySurvivesPngCacheAndTexturePreparation
        legendsFollowDisplayedSourcesAndCoverageNeedsNoNetwork
        legendPositionTracksMapAndSourceSize
        compositeObservationNeverUsesFutureOrStaleWeather
        changingRegionsRetiresPreviousProduct
        noRegionsReturnsTransparentPixelsWithoutNetwork
        cityLightsGlobeDrawsAboveDetailAndBelowRadar
        forecastHeatGlobeIsTheRightWayRound
        cityLightsFlatWrapAndOpacity
        flatMapClicksAndDoubleClicks
        partialHistoryRetriesMissingOriginal
        completedLiveTilesSurviveSmallPan
        liveTilesRetryWithoutCameraMovement
        liveTilesRetryDuringCameraMovement
        completedCoverageDoesNotWaitForOldFailures
        liveTileFailureReportsOnceAndRecovers
        liveRadarAtCloseZoom
        catalogRetiresExpiredFramesWithoutANewObservation
        emptyExportRequiresAvailableRasters
        flatControllerLoopRetainsEveryPaint
        globeControllerLoopRetainsEveryPaint
        conciseLoadingLifecycle
        initialFailureRetriesWithoutLosingIntent
        speedChangesRetainFramesAndFinalHold
        globeRadarAboveDetailGeometry
        failedLiveAtlasRetainsPixels
        globePlaybackResidency
        projectionAndRollingHistory
        geometryAndPriority
        queuedExportRetainsItsGeometryAfterCacheEviction
        retainedTransparentTiles
        overlayLoadingMessagesCoexist
        progressiveZoomAndFailures
)
add_test(NAME weather_radar_loading_registration_test
    COMMAND ${CMAKE_COMMAND}
        "-DTEST_EXECUTABLE=$<TARGET_FILE:weather_radar_loading_test>"
        "-DEXPECTED_METHODS=${_weather_radar_loading_cases}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/verify_qttest_registration.cmake")
set_tests_properties(weather_radar_loading_registration_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 15)
foreach(_case IN LISTS _weather_radar_loading_cases)
    add_test(NAME weather_radar_loading_${_case}_test
        COMMAND weather_radar_loading_test ${_case})
    set_tests_properties(weather_radar_loading_${_case}_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
endforeach()

# Opt-in: the native GPU radar upload and shader alpha-filtering contract. It
# needs a real OpenGL 3.2 context, which no CI lane has. Enable on a machine
# with a GPU; once enabled it fails, rather than skips, without a GL context.
option(AETHER_ENABLE_RADAR_GL_TEST
       "Build and register the opt-in native-GPU weather radar texture test" OFF)
if(AETHER_ENABLE_RADAR_GL_TEST)
    add_executable(weather_radar_texture_gl_test tests/weather_radar_texture_gl_test.cpp)
    target_include_directories(weather_radar_texture_gl_test PRIVATE src)
    target_link_libraries(weather_radar_texture_gl_test PRIVATE Qt6::Core Qt6::Gui Qt6::OpenGL)
    add_test(NAME weather_radar_texture_gl_test COMMAND weather_radar_texture_gl_test)
    set_tests_properties(weather_radar_texture_gl_test PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 60 ENVIRONMENT "AETHERSDR_TEST_RADAR_GL=1")
endif()

# Globe drag and roll are independent interaction axes. This pure state test
# guards the default level orientation, pole bounds and normalization without
# requiring an OpenGL context or tile network.
add_executable(globe_navigation_test tests/globe_navigation_test.cpp)
target_include_directories(globe_navigation_test PRIVATE src)
target_link_libraries(globe_navigation_test PRIVATE Qt6::Core Qt6::Gui)
add_test(NAME globe_navigation_test COMMAND globe_navigation_test)

# PSK Reporter map query scope and the UTC solar-position math used by the
# optional day/night overlay. No network access is performed.
add_executable(psk_reporter_map_behavior_test
    tests/psk_reporter_map_behavior_test.cpp)
target_include_directories(psk_reporter_map_behavior_test PRIVATE src)
target_link_libraries(psk_reporter_map_behavior_test PRIVATE
    aethercore Qt6::Core)
add_test(NAME psk_reporter_map_behavior_test
    COMMAND psk_reporter_map_behavior_test)

# Frameless-window geometry restore (#4328) — blob parse + the caption-free
# re-clamp.  Windows-only in effect, but the logic is pure, so it is pinned on
# every platform; case 4 drives a real QWidget so a future Qt changing the
# saveGeometry() layout or dropping the clamp fails here instead of silently
# misplacing the main window.
add_executable(window_geometry_restore_test
    tests/window_geometry_restore_test.cpp
    src/gui/WindowGeometryRestore.cpp
)
target_include_directories(window_geometry_restore_test PRIVATE src)
target_link_libraries(window_geometry_restore_test PRIVATE Qt6::Widgets)
add_test(NAME window_geometry_restore_test COMMAND window_geometry_restore_test)
set_tests_properties(window_geometry_restore_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Aetherial Audio Channel Strip toggle: a minimized window still reports
# isVisible() and show() does not un-minimize it, so the old toggle could not
# reopen the strip once minimized.  Drives a real QWidget offscreen so both Qt
# behaviours are pinned rather than assumed.
add_executable(window_show_state_test
    tests/window_show_state_test.cpp
    src/gui/WindowShowState.cpp
)
target_include_directories(window_show_state_test PRIVATE src)
target_link_libraries(window_show_state_test PRIVATE Qt6::Widgets)
add_test(NAME window_show_state_test COMMAND window_show_state_test)
set_tests_properties(window_show_state_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Workspace canvas (RFC #4887) phase 1 — normalized geometry.  Pure logic, no
# widgets: the edge-rounding rule that keeps tiled items seam-free, and the
# resolution independence the whole RFC rests on, are pinned on every platform.
add_executable(workspace_geometry_test
    tests/workspace_geometry_test.cpp
    src/gui/workspace/WorkspaceGeometry.cpp
)
target_include_directories(workspace_geometry_test PRIVATE src)
target_link_libraries(workspace_geometry_test PRIVATE Qt6::Core)
add_test(NAME workspace_geometry_test COMMAND workspace_geometry_test)

# Workspace canvas (RFC #4887) phase 1 — the canvas model: membership,
# placement clamping, hit testing, and the dense-contiguous z invariant that
# keeps raise/lower working after arbitrarily many operations.
add_executable(workspace_layout_test
    tests/workspace_layout_test.cpp
    src/gui/workspace/CanvasLayout.cpp
    src/gui/workspace/WorkspaceGeometry.cpp
)
target_include_directories(workspace_layout_test PRIVATE src)
target_link_libraries(workspace_layout_test PRIVATE Qt6::Core)
add_test(NAME workspace_layout_test COMMAND workspace_layout_test)

# Workspace canvas (RFC #4887) phase 1 — the widget half, offscreen: model
# answers applied to real geometry and real Qt stacking, plus the take-vs-remove
# ownership contract phase 3 depends on.
add_executable(workspace_canvas_widget_test
    tests/workspace_canvas_widget_test.cpp
    src/gui/workspace/CanvasInteraction.cpp
    src/gui/workspace/CanvasItemFrame.cpp
    src/gui/workspace/CanvasLayout.cpp
    src/gui/workspace/WorkspaceCanvas.cpp
    src/gui/workspace/WorkspaceGeometry.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(workspace_canvas_widget_test PRIVATE src)
target_link_libraries(workspace_canvas_widget_test PRIVATE Qt6::Widgets Qt6::Test)
add_test(NAME workspace_canvas_widget_test COMMAND workspace_canvas_widget_test)
set_tests_properties(workspace_canvas_widget_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Workspace canvas (RFC #4887) phase 2 — the document schema.  Pure logic: the
# newer-schema guard that refuses to re-write what a later build wrote, and the
# boundary validation that repairs what it can and reports every repair.
add_executable(workspace_document_test
    tests/workspace_document_test.cpp
    src/gui/workspace/WorkspaceDocument.cpp
    src/gui/workspace/WorkspaceGeometry.cpp
)
target_include_directories(workspace_document_test PRIVATE src)
target_link_libraries(workspace_document_test PRIVATE Qt6::Core)
add_test(NAME workspace_document_test COMMAND workspace_document_test)

# Workspace canvas (RFC #4887) phase 2 — Classic geometry and the one-way
# migration off the legacy layout keys, against a real AppSettings in a
# temporary home.  Pins that every pan layout id tiles the surface exactly, and
# that migration leaves floating pans and applets alone (RFC decision 1).
add_executable(workspace_migration_test
    tests/workspace_migration_test.cpp
    src/gui/workspace/ClassicLayout.cpp
    src/gui/workspace/WorkspaceDocument.cpp
    src/gui/workspace/WorkspaceGeometry.cpp
    src/gui/workspace/WorkspaceMigration.cpp
)
target_include_directories(workspace_migration_test PRIVATE src tests)
target_link_libraries(workspace_migration_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(workspace_migration_test PROPERTIES AUTOMOC ON)
add_test(NAME workspace_migration_test COMMAND workspace_migration_test)

# Workspace canvas (RFC #4887) phase 2 — persistence and the auto-commit
# contract (decision 7): gestures coalesce into one whole-document write, the
# write is verified against the FILE rather than the settings cache, and a
# restore replay never writes back what it is reading (#4427).
add_executable(workspace_store_test
    tests/workspace_store_test.cpp
    src/gui/workspace/ClassicLayout.cpp
    src/gui/workspace/WorkspaceDocument.cpp
    src/gui/workspace/WorkspaceGeometry.cpp
    src/gui/workspace/WorkspaceMigration.cpp
    src/gui/workspace/WorkspaceStore.cpp
)
target_include_directories(workspace_store_test PRIVATE src tests)
target_link_libraries(workspace_store_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(workspace_store_test PROPERTIES AUTOMOC ON)
add_test(NAME workspace_store_test COMMAND workspace_store_test)

# Workspace canvas (RFC #4887) phase 5 — the pure interaction core: hit
# zones, anchored resize (the anchored edge must never move), and the snap
# solver (snaps only the gripped edges, never below the minimum).
add_executable(workspace_interaction_test
    tests/workspace_interaction_test.cpp
    src/gui/workspace/CanvasInteraction.cpp
    src/gui/workspace/WorkspaceGeometry.cpp
)
target_include_directories(workspace_interaction_test PRIVATE src)
target_link_libraries(workspace_interaction_test PRIVATE Qt6::Core Qt6::Gui)
add_test(NAME workspace_interaction_test COMMAND workspace_interaction_test)

# Workspace canvas (RFC #4887) phase 3 — DockMode::Canvas at the manager
# level: slot-preserving detach/return, float-docks-first, the evictor
# routing, width-cap lift (#3451 on canvas), and a stored "canvas" mode
# restoring panel-docked.
add_executable(workspace_container_mode_test
    tests/workspace_container_mode_test.cpp
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    src/gui/containers/ContainerManager.cpp
    src/gui/containers/ContainerTitleBar.cpp
    src/gui/containers/ContainerWidget.cpp
    src/gui/containers/FloatingContainerWindow.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(workspace_container_mode_test PRIVATE src tests)
target_link_libraries(workspace_container_mode_test PRIVATE
    Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(workspace_container_mode_test PROPERTIES AUTOMOC ON)
add_test(NAME workspace_container_mode_test COMMAND workspace_container_mode_test)
set_tests_properties(workspace_container_mode_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Workspace canvas (RFC #4887) phase 3 — the controller end to end: first
# enable migrates and places, explicit returns forget the canvas home while
# closes keep it, drops move/place through the canvas's real event path, and
# an unusable store fails the enable without moving a widget.
add_executable(workspace_controller_test
    tests/workspace_controller_test.cpp
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    src/gui/containers/ContainerManager.cpp
    src/gui/containers/ContainerTitleBar.cpp
    src/gui/containers/ContainerWidget.cpp
    src/gui/containers/FloatingContainerWindow.cpp
    src/gui/workspace/CanvasInteraction.cpp
    src/gui/workspace/CanvasItemFrame.cpp
    src/gui/workspace/CanvasLayout.cpp
    src/gui/workspace/ClassicLayout.cpp
    src/gui/workspace/WorkspaceCanvas.cpp
    src/gui/workspace/WorkspaceController.cpp
    src/gui/workspace/WorkspaceDocument.cpp
    src/gui/workspace/WorkspaceGeometry.cpp
    src/gui/workspace/WorkspaceMigration.cpp
    src/gui/workspace/WorkspaceStore.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(workspace_controller_test PRIVATE src tests)
target_link_libraries(workspace_controller_test PRIVATE
    Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(workspace_controller_test PROPERTIES AUTOMOC ON)
add_test(NAME workspace_controller_test COMMAND workspace_controller_test)
set_tests_properties(workspace_controller_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Demo RX engine on a worker thread (#4878) — the generator's thread affinity,
# 24 kHz long-run pacing on a coarse timer, keyed-mute, stallscope, and queued
# controls. Pure QObject + event loop; no widgets, no radio.
add_executable(sim_signal_source_test
    tests/sim_signal_source_test.cpp
    src/core/backends/sim/SimSignalSource.cpp
    src/core/backends/sim/NoiseMixer.cpp
)
target_include_directories(sim_signal_source_test PRIVATE src)
target_link_libraries(sim_signal_source_test PRIVATE Qt6::Core Qt6::Test)
set_target_properties(sim_signal_source_test PROPERTIES AUTOMOC ON)
add_test(NAME sim_signal_source_test COMMAND sim_signal_source_test)

# KiwiSDR band-recall re-bind policy (#4158) — header-only, pure logic.
add_executable(kiwi_rebind_tracker_test tests/kiwi_rebind_tracker_test.cpp)
target_include_directories(kiwi_rebind_tracker_test PRIVATE src)
target_link_libraries(kiwi_rebind_tracker_test PRIVATE Qt6::Core)
add_test(NAME kiwi_rebind_tracker_test COMMAND kiwi_rebind_tracker_test)

# Center Lock band-recall re-bind policy — header-only, pure logic.
add_executable(center_lock_rebind_tracker_test tests/center_lock_rebind_tracker_test.cpp)
target_include_directories(center_lock_rebind_tracker_test PRIVATE src)
target_link_libraries(center_lock_rebind_tracker_test PRIVATE Qt6::Core)
add_test(NAME center_lock_rebind_tracker_test COMMAND center_lock_rebind_tracker_test)

# In-use radio share gate (#4448), single-sourced for both connect paths — header-only.
add_executable(connection_sharing_policy_test tests/connection_sharing_policy_test.cpp)
target_include_directories(connection_sharing_policy_test PRIVATE src)
target_link_libraries(connection_sharing_policy_test PRIVATE Qt6::Core)
add_test(NAME connection_sharing_policy_test COMMAND connection_sharing_policy_test)

# Last-session DAX restore window + quit-time key prune (#4558) — header-only.
add_executable(dax_restore_policy_test tests/dax_restore_policy_test.cpp)
target_include_directories(dax_restore_policy_test PRIVATE src)
target_link_libraries(dax_restore_policy_test PRIVATE Qt6::Core)
add_test(NAME dax_restore_policy_test COMMAND dax_restore_policy_test)

# Active-slice policy during FLEX band-stack teardown/rebuild — header-only.
add_executable(band_recall_slice_selection_policy_test
    tests/band_recall_slice_selection_policy_test.cpp
)
target_include_directories(band_recall_slice_selection_policy_test PRIVATE src)
target_link_libraries(band_recall_slice_selection_policy_test PRIVATE Qt6::Core)
add_test(NAME band_recall_slice_selection_policy_test
    COMMAND band_recall_slice_selection_policy_test)

# Pins RadioModel slice status connect-enumeration adoption and ensures zero active=1 commands are sent.
add_executable(radiomodel_slice_connect_enumeration_test
    tests/radiomodel_slice_connect_enumeration_test.cpp
)
target_include_directories(radiomodel_slice_connect_enumeration_test PRIVATE src)
target_link_libraries(radiomodel_slice_connect_enumeration_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME radiomodel_slice_connect_enumeration_test
    COMMAND radiomodel_slice_connect_enumeration_test)

# When that policy applies — the window opened by an actually-dispatched
# `display pan set <pan> band=` write. Header-only.
add_executable(band_recall_selection_guard_test
    tests/band_recall_selection_guard_test.cpp
)
target_include_directories(band_recall_selection_guard_test PRIVATE src)
target_link_libraries(band_recall_selection_guard_test PRIVATE Qt6::Core)
add_test(NAME band_recall_selection_guard_test
    COMMAND band_recall_selection_guard_test)

# The typed frequency a band recall was asked for, held until the radio has
# re-created the slice (#7664). Header-only.
add_executable(band_recall_typed_tune_test
    tests/band_recall_typed_tune_test.cpp
)
target_include_directories(band_recall_typed_tune_test PRIVATE src)
target_link_libraries(band_recall_typed_tune_test PRIVATE Qt6::Core)
add_test(NAME band_recall_typed_tune_test
    COMMAND band_recall_typed_tune_test)

add_executable(declared_bands_test
    tests/declared_bands_test.cpp
    src/models/DeclaredBands.cpp
)
target_include_directories(declared_bands_test PRIVATE src)
target_link_libraries(declared_bands_test PRIVATE Qt6::Core)
add_test(NAME declared_bands_test COMMAND declared_bands_test)

# Pins the BandDefs.h band edges through BandSettings::bandForFrequency() —
# the lookup every frequency->band consumer shares, including the TX-filter
# PTT preflight. #4723 shipped a 60m upper edge 1.3 kHz below the top of a
# legal channel and nothing in the tree noticed.
add_executable(band_edges_test
    tests/band_edges_test.cpp
    src/models/BandSettings.cpp
)
target_include_directories(band_edges_test PRIVATE src)
target_link_libraries(band_edges_test PRIVATE Qt6::Core)
add_test(NAME band_edges_test COMMAND band_edges_test)

# SpotHub Spot List: every band the Band column can show has a checkbox, so
# 2 m and 70 cm spots can be hidden (#7742). Pure functions, Qt Core only.
add_executable(spot_band_filter_test
    tests/spot_band_filter_test.cpp
    src/models/BandSettings.cpp
)
target_include_directories(spot_band_filter_test PRIVATE src)
target_link_libraries(spot_band_filter_test PRIVATE Qt6::Core)
add_test(NAME spot_band_filter_test COMMAND spot_band_filter_test)

add_executable(band_shortcut_data_test
    tests/band_shortcut_data_test.cpp
)
target_include_directories(band_shortcut_data_test PRIVATE src)
add_test(NAME band_shortcut_data_test COMMAND band_shortcut_data_test)

# Band-plan segment labels feed isVoiceSegmentLabel(), which gates S-History /
# QRM voice detection — a label carrying no recognised emission token silently
# switches voice markers off for that spectrum. Reads the shipped resource, so
# the assertion is about the file that actually ships (#4723).
add_executable(bandplan_voice_labels_test
    tests/bandplan_voice_labels_test.cpp
    src/core/VoiceSignalDetector.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(bandplan_voice_labels_test PRIVATE src)
target_link_libraries(bandplan_voice_labels_test PRIVATE Qt6::Core Qt6::Gui)
add_test(NAME bandplan_voice_labels_test COMMAND bandplan_voice_labels_test)

# Deterministic S-History detection from synthetic FFT bins, without a radio.
add_executable(voice_signal_detector_test tests/voice_signal_detector_test.cpp)
target_include_directories(voice_signal_detector_test PRIVATE src)
target_link_libraries(voice_signal_detector_test PRIVATE aethercore Qt6::Test)
add_test(NAME voice_signal_detector_test COMMAND voice_signal_detector_test)

# The non-Flex spectrum boundary drops a frame with a non-finite bin. Socket-free:
# the simulator backend is built through the production family switch, never dialed.
add_executable(backend_spectrum_frame_guard_test tests/backend_spectrum_frame_guard_test.cpp)
target_include_directories(backend_spectrum_frame_guard_test PRIVATE src tests)
target_link_libraries(backend_spectrum_frame_guard_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME backend_spectrum_frame_guard_test COMMAND backend_spectrum_frame_guard_test)

# IARU R1 / SSA rows match their charts, including the optional `usage`
# annotation; loads through BandPlanManager so parser and resource are
# checked together (#4667).
add_executable(bandplan_usage_resource_test
    tests/bandplan_usage_resource_test.cpp
    src/models/BandPlanManager.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(bandplan_usage_resource_test PRIVATE src)
target_link_libraries(bandplan_usage_resource_test PRIVATE Qt6::Core Qt6::Gui)
add_test(NAME bandplan_usage_resource_test COMMAND bandplan_usage_resource_test)

add_executable(radio_discovery_test
    tests/radio_discovery_test.cpp
    src/core/RadioDiscovery.cpp
)
target_include_directories(radio_discovery_test PRIVATE src)
target_compile_definitions(radio_discovery_test PRIVATE AETHERSDR_TESTING)
target_link_libraries(radio_discovery_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME radio_discovery_test COMMAND radio_discovery_test)

# Agent automation bridge phaseful-gesture lifecycle (#4353). Uses two real
# QLocalSocket clients so the regression proves an independent request can run
# The server binds a unique current-user QLocalServer name; exit 77 if unavailable.
# while a QSlider remains genuinely down, plus auth/read-only/TX cleanup rails.
# Retained until its refusal and TX-cleanup assertions have a socket-free
# injected replacement; live automation cannot prove that a non-event occurred.
add_executable(automation_server_gesture_test
    tests/automation_server_gesture_test.cpp
)
target_include_directories(automation_server_gesture_test PRIVATE src tests)
target_link_libraries(automation_server_gesture_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Widgets
)
set_target_properties(automation_server_gesture_test PROPERTIES AUTOMOC ON)
add_test(NAME automation_server_gesture_test COMMAND automation_server_gesture_test)
set_tests_properties(automation_server_gesture_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" SKIP_RETURN_CODE 77)

add_executable(client_quindar_test
    tests/client_quindar_test.cpp
    src/core/ClientQuindarTone.cpp
)
target_include_directories(client_quindar_test PRIVATE src)
target_link_libraries(client_quindar_test PRIVATE Qt6::Core)
add_test(NAME client_quindar_test COMMAND client_quindar_test)

add_executable(tx_mic_channel_normalizer_test
    tests/tx_mic_channel_normalizer_test.cpp
    src/core/TxCaptureBuffer.cpp
    src/core/TxMicChannelNormalizer.cpp
    $<TARGET_OBJECTS:aether_test_resampler>
)
target_include_directories(tx_mic_channel_normalizer_test PRIVATE
    src
    ${CMAKE_SOURCE_DIR}/third_party/r8brain
)
target_link_libraries(tx_mic_channel_normalizer_test PRIVATE Qt6::Core)
add_test(NAME tx_mic_channel_normalizer_test COMMAND tx_mic_channel_normalizer_test)

# The packed TX chain order: 16 four-bit slots round-trip, an order that does
# not fit is reported instead of truncated, and the load-time migration keeps
# the saved order and appends stages an upgrade adds (RFC #4836 precursor).
add_executable(tx_chain_layout_test tests/tx_chain_layout_test.cpp)
target_include_directories(tx_chain_layout_test PRIVATE src)
target_link_libraries(tx_chain_layout_test PRIVATE aethercore Qt6::Core)
add_test(NAME tx_chain_layout_test COMMAND tx_chain_layout_test)

# The chain order between AudioEngine and the settings file: persisted equals
# running, a saved list keeps its order and gains missing stages, and repeated
# names from a hand-edited file or an imported preset are dropped, not packed.
# Isolated settings (TestSettingsProfile); no audio device, no radio.
add_executable(tx_chain_settings_test tests/tx_chain_settings_test.cpp)
target_compile_definitions(tx_chain_settings_test PRIVATE
    CLARITY_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/clarity")
target_include_directories(tx_chain_settings_test PRIVATE src tests)
target_link_libraries(tx_chain_settings_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME tx_chain_settings_test COMMAND tx_chain_settings_test)

add_executable(tx_voice_processor_test
    tests/tx_voice_processor_test.cpp
)
target_compile_definitions(tx_voice_processor_test PRIVATE
    CLARITY_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/clarity")
target_include_directories(tx_voice_processor_test PRIVATE src)
target_link_libraries(tx_voice_processor_test PRIVATE aethercore Qt6::Core)
add_test(NAME tx_voice_processor_test COMMAND tx_voice_processor_test)

# Pins the SkyRoof-parity WFM DSP chain: NCO offset correction removes the
# discriminator DC term (fixed pan + Doppler-stepped slice), twin linear-phase
# resamplers deliver exactly 48 kHz from any native DAX IQ rate, and streaming
# state is continuous across block boundaries.
add_executable(wfm_dsp_test
    tests/wfm_dsp_test.cpp
    src/core/WfmDsp.cpp
    $<TARGET_OBJECTS:aether_test_resampler>
)
target_include_directories(wfm_dsp_test PRIVATE
    src
    ${CMAKE_SOURCE_DIR}/third_party/r8brain
)
target_link_libraries(wfm_dsp_test PRIVATE Qt6::Core)
add_test(NAME wfm_dsp_test COMMAND wfm_dsp_test)

# Pins the C-QUAM AM-stereo decoder against a synthesised composite: stereo
# separation, 25 Hz pilot gating (no false lock on mono or noise), carrier
# acquisition, and both IQ source rates (Flex DAX IQ, KiwiSDR "iq").
add_executable(cquam_dsp_test
    tests/cquam_dsp_test.cpp
    src/core/CquamDsp.cpp
    $<TARGET_OBJECTS:aether_test_resampler>
)
target_include_directories(cquam_dsp_test PRIVATE
    src
    ${CMAKE_SOURCE_DIR}/third_party/r8brain
)
target_link_libraries(cquam_dsp_test PRIVATE Qt6::Core)
add_test(NAME cquam_dsp_test COMMAND cquam_dsp_test)

# Hardware-gated functional test for the optional NVIDIA AFX GPU denoiser.
# Built only when the feature is enabled; SKIPs at runtime without a pack/GPU.
if(ENABLE_NVIDIA_AFX AND ((UNIX AND NOT APPLE) OR WIN32) AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    add_executable(nvidia_afx_filter_test
        tests/nvidia_afx_filter_test.cpp
        src/core/NvidiaAfxFilter.cpp
        src/core/Resampler.cpp
    )
    target_compile_definitions(nvidia_afx_filter_test PRIVATE HAVE_NVIDIA_AFX)
    target_include_directories(nvidia_afx_filter_test PRIVATE
        src
        ${CMAKE_SOURCE_DIR}/third_party/r8brain
    )
    target_link_libraries(nvidia_afx_filter_test PRIVATE Qt6::Core)
    if(UNIX)
        target_link_libraries(nvidia_afx_filter_test PRIVATE ${CMAKE_DL_LIBS})
    endif()
    add_test(NAME nvidia_afx_filter_test COMMAND nvidia_afx_filter_test)
    set_tests_properties(nvidia_afx_filter_test PROPERTIES SKIP_RETURN_CODE 77)

    # The BNR pack's failure lines on aether.nvafx that the docs Log Analyzer
    # matches (#6285). Socket-free: imports a missing archive, never install().
    add_executable(nvidia_afx_pack_log_test tests/nvidia_afx_pack_log_test.cpp)
    target_include_directories(nvidia_afx_pack_log_test PRIVATE src)
    target_link_libraries(nvidia_afx_pack_log_test PRIVATE aethercore Qt6::Core)
    add_test(NAME nvidia_afx_pack_log_test COMMAND nvidia_afx_pack_log_test)
endif()

# Exact qWAVE DSCP request/rollback, with injected native operations; no sockets.
add_executable(vita_dscp_flow_test tests/vita_dscp_flow_test.cpp)
target_include_directories(vita_dscp_flow_test PRIVATE src)
add_test(NAME vita_dscp_flow_test COMMAND vita_dscp_flow_test)

# Socket-free: unbound native IPv4/IPv6 UDP descriptors (no bind, send or connect);
# checks the marker sets the option that marks each family. Exit 77 without IPv6.
add_executable(vita_dscp_family_test tests/vita_dscp_family_test.cpp
    src/core/backends/flex/VitaDscpMarker.cpp)
target_include_directories(vita_dscp_family_test PRIVATE src)
target_link_libraries(vita_dscp_family_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME vita_dscp_family_test COMMAND vita_dscp_family_test)
set_tests_properties(vita_dscp_family_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 10)

# SOCKETS: two ephemeral IPv4 UDP sockets on 127.0.0.1, our own sender/sink.
# Tests the native marker across close/rebind; no firmware peer or RF.
add_executable(vita_dscp_socket_test tests/vita_dscp_socket_test.cpp
    src/core/backends/flex/VitaDscpMarker.cpp)
target_include_directories(vita_dscp_socket_test PRIVATE src)
target_link_libraries(vita_dscp_socket_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME vita_dscp_socket_test COMMAND vita_dscp_socket_test)
set_tests_properties(vita_dscp_socket_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 10)

# SOCKETS: production ephemeral IPv4 VITA socket (LAN uses AnyIPv4, WAN too)
# plus our own ephemeral loopback sink. Cold RadioConnection never dials;
# no radio/firmware peer. Injected QoS denial must leave all bind paths usable.
add_executable(vita_dscp_stream_test tests/vita_dscp_stream_test.cpp)
target_include_directories(vita_dscp_stream_test PRIVATE src tests)
target_link_libraries(vita_dscp_stream_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME vita_dscp_stream_test COMMAND vita_dscp_stream_test)
set_tests_properties(vita_dscp_stream_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 10)

# Socket-free production WAN cadence, encoding, qualification and lifecycle.
# Only terminal bind/write operations are injected; QTimer delivery stays real.
add_executable(wan_udp_keepalive_test tests/wan_udp_keepalive_test.cpp)
target_include_directories(wan_udp_keepalive_test PRIVATE src tests)
target_link_libraries(wan_udp_keepalive_test PRIVATE aethercore Qt6::Core)
add_test(NAME wan_udp_keepalive_test COMMAND wan_udp_keepalive_test)
set_tests_properties(wan_udp_keepalive_test PROPERTIES TIMEOUT 25)

# Socket-free: injected LAN bind/write; drives start(), rebind, receive and the keepalive timer.
add_executable(lan_udp_keepalive_test tests/lan_udp_keepalive_test.cpp)
target_include_directories(lan_udp_keepalive_test PRIVATE src tests)
target_link_libraries(lan_udp_keepalive_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME lan_udp_keepalive_test COMMAND lan_udp_keepalive_test)
set_tests_properties(lan_udp_keepalive_test PROPERTIES TIMEOUT 25)

# SOCKETS: manual check of the production ephemeral IPv4 VITA socket and two
# own loopback UDP sinks. No firmware peer or RF. Build/run explicitly.
# not registered: opt-in real socket wiring; default coverage above is socket-free.
add_executable(wan_udp_keepalive_socket_test EXCLUDE_FROM_ALL tests/wan_udp_keepalive_socket_test.cpp)
target_include_directories(wan_udp_keepalive_socket_test PRIVATE src tests)
target_link_libraries(wan_udp_keepalive_socket_test PRIVATE aethercore Qt6::Core Qt6::Network)

# PanadapterStream's rate-limited VITA-49 sequence-error line and its text, which
# the docs Log Analyzer matches (#6285). Socket-free: meter packets are fed to
# processDatagram() on a stream that never binds.
add_executable(vita_sequence_loss_log_test tests/vita_sequence_loss_log_test.cpp)
target_include_directories(vita_sequence_loss_log_test PRIVATE src)
target_link_libraries(vita_sequence_loss_log_test PRIVATE aethercore Qt6::Core)
add_test(NAME vita_sequence_loss_log_test COMMAND vita_sequence_loss_log_test)

# Socket-free bounded VITA resequencing and actual PCM/Opus decode/PLC.
add_executable(vita_rx_reorder_test tests/vita_rx_reorder_test.cpp)
target_include_directories(vita_rx_reorder_test PRIVATE src)
target_link_libraries(vita_rx_reorder_test PRIVATE Qt6::Core)
add_test(NAME vita_rx_reorder_test COMMAND vita_rx_reorder_test)

add_executable(vita_rx_reorder_audio_test tests/vita_rx_reorder_audio_test.cpp)
target_include_directories(vita_rx_reorder_audio_test PRIVATE src)
target_link_libraries(vita_rx_reorder_audio_test PRIVATE aethercore Qt6::Core)
add_test(NAME vita_rx_reorder_audio_test COMMAND vita_rx_reorder_audio_test)

# RadioModel restarts remote_audio_rx's VITA-49 sequence tracking when the radio
# reports the stream adopted or removed (#6285). Socket-free: status lines go to
# the model's router and packets straight to processDatagram().
add_executable(remote_audio_rx_sequence_restart_test tests/remote_audio_rx_sequence_restart_test.cpp)
target_include_directories(remote_audio_rx_sequence_restart_test PRIVATE src tests)
target_link_libraries(remote_audio_rx_sequence_restart_test PRIVATE aethercore Qt6::Core)
add_test(NAME remote_audio_rx_sequence_restart_test COMMAND remote_audio_rx_sequence_restart_test)

# The start-up "Platform: Qt platform plugin" line and its fallback line (#6285).
# Pure: no QGuiApplication.
add_executable(qt_platform_choice_test
    tests/qt_platform_choice_test.cpp
    src/QtPlatformChoice.cpp
)
target_include_directories(qt_platform_choice_test PRIVATE src)
target_link_libraries(qt_platform_choice_test PRIVATE Qt6::Core)
add_test(NAME qt_platform_choice_test COMMAND qt_platform_choice_test)

# Pure, headless, hardware-free golden matrix for the consolidated audio
# format/rate negotiation policy (#3306). TargetOs is data, so this one binary
# exercises the Windows/macOS/Linux ladders regardless of the CI host.
add_executable(audio_format_negotiation_test
    tests/audio_format_negotiation_test.cpp
    src/core/AudioFormatNegotiator.cpp
)
target_include_directories(audio_format_negotiation_test PRIVATE src)
target_link_libraries(audio_format_negotiation_test PRIVATE Qt6::Core)
add_test(NAME audio_format_negotiation_test COMMAND audio_format_negotiation_test)

# Smoke test for the live Qt-Multimedia wrapper (AudioDeviceNegotiator): probes
# the real default devices and round-trips to an openable QAudioFormat. Tolerant
# of headless runners with no audio hardware.
add_executable(audio_device_negotiator_test
    tests/audio_device_negotiator_test.cpp
    src/core/AudioDeviceNegotiator.cpp
    src/core/AudioFormatNegotiator.cpp
)
target_include_directories(audio_device_negotiator_test PRIVATE src)
target_link_libraries(audio_device_negotiator_test PRIVATE Qt6::Core Qt6::Multimedia)
add_test(NAME audio_device_negotiator_test COMMAND audio_device_negotiator_test)
set_tests_properties(audio_device_negotiator_test PROPERTIES SKIP_RETURN_CODE 77)

# Unit test for the AudioOutputRouter sink registry (#3306) — seeding, fan-out,
# and the QPointer guard. Hardware-independent. AudioOutputRouter is a QObject,
# so this relies on the project-global AUTOMOC.
add_executable(audio_output_router_test
    tests/audio_output_router_test.cpp
    src/core/AudioOutputRouter.cpp
)
target_include_directories(audio_output_router_test PRIVATE src)
target_link_libraries(audio_output_router_test PRIVATE Qt6::Core Qt6::Multimedia)
add_test(NAME audio_output_router_test COMMAND audio_output_router_test)

# Saved PC audio device vs. the live one (#6040): a pure policy over device
# ids. No QtMultimedia and no audio device, so it runs on every runner.
add_executable(audio_device_preference_policy_test
    tests/audio_device_preference_policy_test.cpp
)
target_include_directories(audio_device_preference_policy_test PRIVATE src)
target_link_libraries(audio_device_preference_policy_test PRIVATE Qt6::Core)
add_test(NAME audio_device_preference_policy_test COMMAND audio_device_preference_policy_test)

# QtAudioBackendGuard: Qt 6.12's QtMultimedia segfaults enumerating audio
# devices when its PipeWire backend cannot create a client context. One
# executable, two scenarios, each in its own process. PipeWire is pointed at an
# empty config dir, which is exactly the failing condition; no daemon is
# contacted (socket-free). Linux only. Exits 77 when libpipewire is absent.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(qt_audio_backend_guard_test
        tests/qt_audio_backend_guard_test.cpp
        src/core/QtAudioBackendGuard.cpp
    )
    target_include_directories(qt_audio_backend_guard_test PRIVATE src)
    target_link_libraries(qt_audio_backend_guard_test PRIVATE Qt6::Core Qt6::Multimedia ${CMAKE_DL_LIBS})
    set(_aether_empty_pw_conf "${CMAKE_CURRENT_BINARY_DIR}/empty-pipewire-config")
    file(MAKE_DIRECTORY "${_aether_empty_pw_conf}")
    add_test(NAME qt_audio_backend_guard_no_config
             COMMAND qt_audio_backend_guard_test no-config)
    add_test(NAME qt_audio_backend_guard_user_choice
             COMMAND qt_audio_backend_guard_test user-choice)
    set_tests_properties(qt_audio_backend_guard_no_config qt_audio_backend_guard_user_choice
        PROPERTIES SKIP_RETURN_CODE 77
                   ENVIRONMENT "QT_QPA_PLATFORM=offscreen;PIPEWIRE_CONFIG_DIR=${_aether_empty_pw_conf};PIPEWIRE_CONFIG_PREFIX=/nonexistent")
    # Exercise the default-selection path even when the developer has chosen a
    # backend in their shell. The user-choice scenario keeps its explicit value.
    set_property(TEST qt_audio_backend_guard_no_config PROPERTY
        ENVIRONMENT_MODIFICATION "QT_AUDIO_BACKEND=unset:")
    set_property(TEST qt_audio_backend_guard_user_choice APPEND PROPERTY
        ENVIRONMENT "QT_AUDIO_BACKEND=pulseaudio")
endif()

# Pure mode-policy regression for global AetherDSP selection (#4415).
add_executable(aether_dsp_mode_policy_test
    tests/aether_dsp_mode_policy_test.cpp
    src/core/AetherDspModePolicy.cpp
)
target_include_directories(aether_dsp_mode_policy_test PRIVATE src)
target_link_libraries(aether_dsp_mode_policy_test PRIVATE Qt6::Core)
add_test(NAME aether_dsp_mode_policy_test COMMAND aether_dsp_mode_policy_test)

# Hardware-free state-machine coverage for the opt-in TX capture health
# summary. Reproduces the Qt pull-mode Active -> Idle/full-buffer signature and
# verifies anomaly rate limiting without requiring PipeWire or an audio device.
add_executable(tx_capture_health_test
    tests/tx_capture_health_test.cpp
)
target_include_directories(tx_capture_health_test PRIVATE src)
target_link_libraries(tx_capture_health_test PRIVATE Qt6::Core)
add_test(NAME tx_capture_health_test COMMAND tx_capture_health_test)

# #5648 — post-open QFile failures are finalized on the recorder owner thread;
# no socket, device, or radio is involved.
add_executable(qso_recorder_write_error_test
    tests/qso_recorder_write_error_test.cpp
    $<TARGET_OBJECTS:aether_test_qso_recorder>
    src/core/QsoPcmConverter.cpp
    src/core/QsoWavFormat.cpp
    src/core/QsoWavPlayback.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    src/core/AudioDeviceNegotiator.cpp
    src/core/AudioFormatNegotiator.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resampler>
    $<TARGET_OBJECTS:aether_test_slice_model>
    $<TARGET_OBJECTS:aether_test_digital_voice_mode_registry>
)
target_include_directories(qso_recorder_write_error_test PRIVATE
    src
    ${CMAKE_SOURCE_DIR}/third_party/r8brain
)
target_link_libraries(qso_recorder_write_error_test PRIVATE Qt6::Core Qt6::Multimedia)
add_test(NAME qso_recorder_write_error_test COMMAND qso_recorder_write_error_test)

# Regression test for #4003 — QsoRecorder must not dereference a SliceModel that
# was freed (reconnect prune) before recording starts. QPointer auto-nulls the
# reference; the test deletes the slice and asserts the metadata is cleared.
add_executable(qso_recorder_slice_lifetime_test
    tests/qso_recorder_slice_lifetime_test.cpp
    $<TARGET_OBJECTS:aether_test_qso_recorder>
    src/core/QsoPcmConverter.cpp
    src/core/QsoWavFormat.cpp
    src/core/QsoWavPlayback.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    src/core/AudioDeviceNegotiator.cpp
    src/core/AudioFormatNegotiator.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resampler>
    $<TARGET_OBJECTS:aether_test_slice_model>
    $<TARGET_OBJECTS:aether_test_digital_voice_mode_registry>
)
target_include_directories(qso_recorder_slice_lifetime_test PRIVATE
    src
    ${CMAKE_SOURCE_DIR}/third_party/r8brain
)
target_link_libraries(qso_recorder_slice_lifetime_test PRIVATE Qt6::Core Qt6::Multimedia)
add_test(NAME qso_recorder_slice_lifetime_test COMMAND qso_recorder_slice_lifetime_test)

# RFC #5468 A3: real recorder files and concurrent feeds; injected sink only,
# no sockets, audio devices, or radio. Separate targets keep sanitizer scope small.
add_executable(qso_recorder_rates_test
    tests/qso_recorder_rates_test.cpp
    $<TARGET_OBJECTS:aether_test_qso_recorder>
    src/core/QsoPcmConverter.cpp
    src/core/QsoWavFormat.cpp
    src/core/QsoWavPlayback.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    src/core/AudioDeviceNegotiator.cpp
    src/core/AudioFormatNegotiator.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resampler>
    $<TARGET_OBJECTS:aether_test_slice_model>
    $<TARGET_OBJECTS:aether_test_digital_voice_mode_registry>
)
target_include_directories(qso_recorder_rates_test PRIVATE
    src
    ${CMAKE_SOURCE_DIR}/third_party/r8brain
)
target_link_libraries(qso_recorder_rates_test PRIVATE Qt6::Core Qt6::Multimedia)
add_test(NAME qso_recorder_rates_test COMMAND qso_recorder_rates_test)
set_tests_properties(qso_recorder_rates_test PROPERTIES TIMEOUT 120)

add_executable(qso_recorder_playback_lifecycle_test
    tests/qso_recorder_playback_lifecycle_test.cpp
    $<TARGET_OBJECTS:aether_test_qso_recorder>
    src/core/QsoPcmConverter.cpp
    src/core/QsoWavFormat.cpp
    src/core/QsoWavPlayback.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    src/core/AudioDeviceNegotiator.cpp
    src/core/AudioFormatNegotiator.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resampler>
    $<TARGET_OBJECTS:aether_test_slice_model>
    $<TARGET_OBJECTS:aether_test_digital_voice_mode_registry>
)
target_include_directories(qso_recorder_playback_lifecycle_test PRIVATE
    src
    ${CMAKE_SOURCE_DIR}/third_party/r8brain
)
target_link_libraries(qso_recorder_playback_lifecycle_test PRIVATE Qt6::Core Qt6::Multimedia)
add_test(NAME qso_recorder_playback_lifecycle_test COMMAND qso_recorder_playback_lifecycle_test)
set_tests_properties(qso_recorder_playback_lifecycle_test PROPERTIES TIMEOUT 120)

# Audio sinks ended mid-stream discard their queue, never drain it (#7617):
# a source-token pin over every QAudioSink owner and the PortAudio sidetone.
# No audio device, no sockets.
add_executable(audio_sink_retire_source_pin_test tests/audio_sink_retire_source_pin_test.cpp)
target_link_libraries(audio_sink_retire_source_pin_test PRIVATE Qt6::Core)
target_compile_definitions(audio_sink_retire_source_pin_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME audio_sink_retire_source_pin_test COMMAND audio_sink_retire_source_pin_test)
set_tests_properties(audio_sink_retire_source_pin_test PROPERTIES TIMEOUT 30)

# RFC #5468 A3 format/parser/converter helpers: no sockets or audio devices.
add_executable(qso_recording_format_test
    tests/qso_recording_format_test.cpp
)
target_include_directories(qso_recording_format_test PRIVATE src)
target_link_libraries(qso_recording_format_test PRIVATE Qt6::Core)
add_test(NAME qso_recording_format_test COMMAND qso_recording_format_test)

add_executable(qso_recorder_wav_format_test
    tests/qso_recorder_wav_format_test.cpp
    src/core/QsoWavFormat.cpp
)
target_include_directories(qso_recorder_wav_format_test PRIVATE src)
target_link_libraries(qso_recorder_wav_format_test PRIVATE Qt6::Core)
add_test(NAME qso_recorder_wav_format_test COMMAND qso_recorder_wav_format_test)

add_executable(qso_recorder_conversion_test
    tests/qso_recorder_conversion_test.cpp
    src/core/QsoPcmConverter.cpp
    $<TARGET_OBJECTS:aether_test_resampler>
)
target_include_directories(qso_recorder_conversion_test PRIVATE
    src ${CMAKE_SOURCE_DIR}/third_party/r8brain)
target_link_libraries(qso_recorder_conversion_test PRIVATE Qt6::Core)
add_test(NAME qso_recorder_conversion_test COMMAND qso_recorder_conversion_test)

add_executable(qso_recorder_playback_format_test
    tests/qso_recorder_playback_format_test.cpp
    src/core/QsoWavPlayback.cpp
    src/core/QsoWavFormat.cpp
    src/core/QsoPcmConverter.cpp
    $<TARGET_OBJECTS:aether_test_resampler>
)
target_include_directories(qso_recorder_playback_format_test PRIVATE
    src ${CMAKE_SOURCE_DIR}/third_party/r8brain)
target_link_libraries(qso_recorder_playback_format_test PRIVATE Qt6::Core Qt6::Multimedia)
add_test(NAME qso_recorder_playback_format_test COMMAND qso_recorder_playback_format_test)

# #4629 — the start policy alone. Pure/constexpr, no Qt at all: the radio-side
# case (which must NEVER be blocked) is also asserted at compile time.
add_executable(qso_record_start_policy_test
    tests/qso_record_start_policy_test.cpp
)
target_include_directories(qso_record_start_policy_test PRIVATE src)
add_test(NAME qso_record_start_policy_test COMMAND qso_record_start_policy_test)

# #4629 — the recorder honoring that policy: Client-Side + PC Audio off must
# create NO FILE (not merely fail to record), radio-side must still start, and a
# zero-capture recording must raise an error instead of passing for success.
add_executable(qso_recorder_pc_audio_guard_test
    tests/qso_recorder_pc_audio_guard_test.cpp
    $<TARGET_OBJECTS:aether_test_qso_recorder>
    src/core/QsoPcmConverter.cpp
    src/core/QsoWavFormat.cpp
    src/core/QsoWavPlayback.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    src/core/AudioDeviceNegotiator.cpp
    src/core/AudioFormatNegotiator.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resampler>
    $<TARGET_OBJECTS:aether_test_slice_model>
    $<TARGET_OBJECTS:aether_test_digital_voice_mode_registry>
)
target_include_directories(qso_recorder_pc_audio_guard_test PRIVATE
    src
    ${CMAKE_SOURCE_DIR}/third_party/r8brain
)
target_link_libraries(qso_recorder_pc_audio_guard_test PRIVATE Qt6::Core Qt6::Multimedia)
add_test(NAME qso_recorder_pc_audio_guard_test COMMAND qso_recorder_pc_audio_guard_test)

# #5634 — delayed profile-transfer callbacks must retain their operation,
# request, and socket identity without using a firmware peer or listener.
add_executable(profile_transfer_generation_test
    tests/profile_transfer_generation_test.cpp
)
target_include_directories(profile_transfer_generation_test PRIVATE src)
target_link_libraries(profile_transfer_generation_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME profile_transfer_generation_test COMMAND profile_transfer_generation_test)
set_tests_properties(profile_transfer_generation_test PROPERTIES TIMEOUT 120)

# #5634 (sibling) — the same guarantee for DvkWavTransfer's delayed callbacks.
# Binds no socket and opens no listener: the download success path, the only
# one that calls listen(), is deliberately not exercised.
add_executable(dvk_wav_transfer_generation_test
    tests/dvk_wav_transfer_generation_test.cpp
)
target_include_directories(dvk_wav_transfer_generation_test PRIVATE src)
target_link_libraries(dvk_wav_transfer_generation_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME dvk_wav_transfer_generation_test COMMAND dvk_wav_transfer_generation_test)
set_tests_properties(dvk_wav_transfer_generation_test PROPERTIES TIMEOUT 120)

# #5662 — DVK exports stage into QSaveFile and atomically replace an existing
# WAV only after the radio stream is complete. Socket-free injected coverage.
add_executable(dvk_wav_transfer_test
    tests/dvk_wav_transfer_test.cpp
)
target_include_directories(dvk_wav_transfer_test PRIVATE src)
target_link_libraries(dvk_wav_transfer_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME dvk_wav_transfer_test COMMAND dvk_wav_transfer_test)

# #5663 — socket-free DVK upload queue accounting. An injected QTcpSocket
# writer accepts and drains partial spans without binding a radio-peer socket.
add_executable(dvk_wav_upload_test
    tests/dvk_wav_upload_test.cpp
)
target_include_directories(dvk_wav_upload_test PRIVATE src)
target_link_libraries(dvk_wav_upload_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME dvk_wav_upload_test COMMAND dvk_wav_upload_test)

# #6244 — imports become the 24 kHz mono 16-bit PCM a DVK slot plays at the
# right pitch and length, from any common WAV encoding and chunk layout.
add_executable(dvk_wav_converter_test
    tests/dvk_wav_converter_test.cpp
)
target_include_directories(dvk_wav_converter_test PRIVATE src)
target_link_libraries(dvk_wav_converter_test PRIVATE aethercore Qt6::Core)
add_test(NAME dvk_wav_converter_test COMMAND dvk_wav_converter_test)

# #6244 — DvkModel against the SmartSDR API wiki and fw 4.2.20 status lines:
# quoted names with spaces, stop verbs without id, clear + default name, the
# 50004001 license signal, enabled=0.
add_executable(dvk_model_status_test
    tests/dvk_model_status_test.cpp
)
target_include_directories(dvk_model_status_test PRIVATE src tests)
target_link_libraries(dvk_model_status_test PRIVATE aethercore Qt6::Core)
add_test(NAME dvk_model_status_test COMMAND dvk_model_status_test)

# #6244 review — the panel admits one DVK operation at a time from the moment a
# start is sent (not from the radio's echo) and none during a WAV transfer;
# STOP reaches a start still awaiting its echo; PLAY and F-keys key TX.
add_executable(dvk_panel_admission_test
    tests/dvk_panel_admission_test.cpp
    src/gui/DvkPanel.cpp
    src/gui/RoundedMenu.cpp
)
target_include_directories(dvk_panel_admission_test PRIVATE src tests)
target_link_libraries(dvk_panel_admission_test PRIVATE aetherdesktop_support Qt6::Widgets)
add_test(NAME dvk_panel_admission_test COMMAND dvk_panel_admission_test)
set_tests_properties(dvk_panel_admission_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# #6249 — the DVK panel on the canon: every panel token resolves in both
# themes, no colour literals, and each state (selected, empty, preview,
# on-air, recording, refusal) lands on the right widget, driven by fw 4.2.20
# status lines. Set DVK_PANEL_GRAB_DIR to save a PNG of each state.
add_executable(dvk_panel_theme_test
    tests/dvk_panel_theme_test.cpp
    src/gui/DvkPanel.cpp
    src/gui/RoundedMenu.cpp
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(dvk_panel_theme_test PRIVATE src tests)
target_link_libraries(dvk_panel_theme_test PRIVATE aetherdesktop_support Qt6::Widgets)
add_test(NAME dvk_panel_theme_test COMMAND dvk_panel_theme_test)
set_tests_properties(dvk_panel_theme_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# #6257 — click-handled status-bar indicators are operable without a mouse:
# Tab focus, Return/Enter/Space, a Button role with a Press action, and a
# canon-cyan underline while focused.
add_executable(status_indicator_test
    tests/status_indicator_test.cpp
    src/gui/StatusIndicator.cpp
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(status_indicator_test PRIVATE src tests)
target_link_libraries(status_indicator_test PRIVATE aetherdesktop_support Qt6::Widgets)
add_test(NAME status_indicator_test COMMAND status_indicator_test)
set_tests_properties(status_indicator_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# #5640 — QsoRecorder claims filename candidates atomically so a same-second
# recording cannot truncate a populated WAV or a concurrently-created file.
add_executable(qso_recorder_filename_collision_test
    tests/qso_recorder_filename_collision_test.cpp
    $<TARGET_OBJECTS:aether_test_qso_recorder>
    src/core/QsoPcmConverter.cpp
    src/core/QsoWavFormat.cpp
    src/core/QsoWavPlayback.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    src/core/AudioDeviceNegotiator.cpp
    src/core/AudioFormatNegotiator.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resampler>
    $<TARGET_OBJECTS:aether_test_slice_model>
    $<TARGET_OBJECTS:aether_test_digital_voice_mode_registry>
)
target_include_directories(qso_recorder_filename_collision_test PRIVATE
    src
    ${CMAKE_SOURCE_DIR}/third_party/r8brain
)
target_link_libraries(qso_recorder_filename_collision_test PRIVATE Qt6::Core Qt6::Multimedia)
add_test(NAME qso_recorder_filename_collision_test COMMAND qso_recorder_filename_collision_test)

add_executable(profile_transfer_test
    tests/profile_transfer_test.cpp
)
target_include_directories(profile_transfer_test PRIVATE src)
target_link_libraries(profile_transfer_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME profile_transfer_test COMMAND profile_transfer_test)

# #5612 — aborting an in-progress upload during cleanup or socket replacement
# must not let a synchronous disconnect re-enter ProfileTransfer.
add_executable(profile_transfer_cleanup_test
    tests/profile_transfer_cleanup_test.cpp
)
target_include_directories(profile_transfer_cleanup_test PRIVATE src)
target_link_libraries(profile_transfer_cleanup_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME profile_transfer_cleanup_test COMMAND profile_transfer_cleanup_test)

add_executable(waveform_upload_state_test
    tests/waveform_upload_state_test.cpp
    src/core/WaveformUploadState.cpp
)
target_include_directories(waveform_upload_state_test PRIVATE src)
target_link_libraries(waveform_upload_state_test PRIVATE Qt6::Core)
add_test(NAME waveform_upload_state_test COMMAND waveform_upload_state_test)

# Status-bar firmware-currency verdict: version comparison, software-index parse
# and the Flex published-release cache. No widgets; it constructs a FlexBackend
# (whose connection thread starts but never dials) and opens no socket.
add_executable(firmware_currency_test
    tests/firmware_currency_test.cpp
)
# PRIVATE src tests: the target needs tests/ for TestSettingsProfile.h, which
# isolates the settings store the published-release cache test writes to.
target_include_directories(firmware_currency_test PRIVATE src tests)
target_link_libraries(firmware_currency_test PRIVATE aethercore Qt6::Core Qt6::Network)
set_target_properties(firmware_currency_test PROPERTIES AUTOMOC ON)
add_test(NAME firmware_currency_test COMMAND firmware_currency_test)

# #7421 — locating FlexRadio's per-release MD5 hash file: software index ->
# media attachments -> hash file, against saved responses. No network.
add_executable(firmware_md5_url_test
    tests/firmware_md5_url_test.cpp
)
target_include_directories(firmware_md5_url_test PRIVATE src)
target_link_libraries(firmware_md5_url_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME firmware_md5_url_test COMMAND firmware_md5_url_test)

# #5572 — socket-free firmware upload lifecycle. The injected writer exercises
# production queue accounting and terminal handlers without a radio peer.
add_executable(firmware_uploader_test
    tests/firmware_uploader_test.cpp
)
target_include_directories(firmware_uploader_test PRIVATE src)
target_link_libraries(firmware_uploader_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME firmware_uploader_test COMMAND firmware_uploader_test)

# #5572 — socket-free MSI table decoding and exact CAB-member selection.
add_executable(msi_firmware_metadata_test tests/msi_firmware_metadata_test.cpp)
target_include_directories(msi_firmware_metadata_test PRIVATE src)
target_link_libraries(msi_firmware_metadata_test PRIVATE aethercore Qt6::Core)
add_test(NAME msi_firmware_metadata_test COMMAND msi_firmware_metadata_test)

# #5958: socket-free capability policy; no discovery, transport, or radio peer.
add_executable(tx_audio_path_policy_test tests/tx_audio_path_policy_test.cpp)
target_include_directories(tx_audio_path_policy_test PRIVATE src)
target_link_libraries(tx_audio_path_policy_test PRIVATE Qt6::Core)
add_test(NAME tx_audio_path_policy_test COMMAND tx_audio_path_policy_test)

# Socket-free status clock, menu, and isolated client preferences (#5010).
add_executable(status_bar_clock_test
    tests/status_bar_clock_test.cpp
    src/gui/StatusBarDateTimeWidget.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(status_bar_clock_test PRIVATE src)
target_link_libraries(status_bar_clock_test PRIVATE Qt6::Widgets Qt6::Test)
set_target_properties(status_bar_clock_test PROPERTIES AUTOMOC ON)
add_test(NAME status_bar_clock_test COMMAND status_bar_clock_test)
set_tests_properties(status_bar_clock_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# #6331: socket-free status row sizing and notices; no radio peer.
add_executable(status_bar_message_test
    tests/status_bar_message_test.cpp
    src/gui/StatusBarMessageOverlay.h
)
target_include_directories(status_bar_message_test PRIVATE src)
target_link_libraries(status_bar_message_test PRIVATE Qt6::Widgets Qt6::Test)
add_test(NAME status_bar_message_test COMMAND status_bar_message_test)
set_tests_properties(status_bar_message_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# An offline ATU status transition announces its fault with the status bar hidden.
add_executable(atu_fault_announcement_test
    tests/atu_fault_announcement_test.cpp
    src/gui/StatusBarMessageOverlay.h
)
target_include_directories(atu_fault_announcement_test PRIVATE src)
target_link_libraries(atu_fault_announcement_test PRIVATE aethercore Qt6::Widgets Qt6::Test)
set_target_properties(atu_fault_announcement_test PROPERTIES AUTOMOC ON)
add_test(NAME atu_fault_announcement_test COMMAND atu_fault_announcement_test)
set_tests_properties(atu_fault_announcement_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    SKIP_RETURN_CODE 77)

add_executable(radio_message_presenter_test
    tests/radio_message_presenter_test.cpp
    src/gui/RadioMessagePresenter.cpp
    src/gui/FramelessMessageBox.cpp
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
)
target_include_directories(radio_message_presenter_test PRIVATE src tests)
target_link_libraries(radio_message_presenter_test PRIVATE aethercore Qt6::Widgets Qt6::Test)
set_target_properties(radio_message_presenter_test PROPERTIES AUTOMOC ON)
add_test(NAME radio_message_presenter_test COMMAND radio_message_presenter_test)
set_tests_properties(radio_message_presenter_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 30)

# #7078: socket-free voice-key notice and MIC readiness policy.
add_executable(tx_voice_key_notice_test tests/tx_voice_key_notice_test.cpp)
target_include_directories(tx_voice_key_notice_test PRIVATE src)
target_link_libraries(tx_voice_key_notice_test PRIVATE Qt6::Core)
add_test(NAME tx_voice_key_notice_test COMMAND tx_voice_key_notice_test)

# The quiet-microphone verdict from a fake capture meter; no audio device.
add_executable(quiet_mic_detector_test tests/quiet_mic_detector_test.cpp)
target_include_directories(quiet_mic_detector_test PRIVATE src)
target_link_libraries(quiet_mic_detector_test PRIVATE Qt6::Core)
add_test(NAME quiet_mic_detector_test COMMAND quiet_mic_detector_test)

# The system input level helper over an injected property backend; it reads and
# sets no real device.
add_executable(os_input_volume_test tests/os_input_volume_test.cpp)
target_include_directories(os_input_volume_test PRIVATE src)
target_link_libraries(os_input_volume_test PRIVATE aethercore Qt6::Core)
add_test(NAME os_input_volume_test COMMAND os_input_volume_test)

# The quiet-microphone notice and the raise dialog: a level is written only from
# the dialog's accept button. Fake property backend, offscreen.
add_executable(mic_input_level_controller_test
    tests/mic_input_level_controller_test.cpp
    src/gui/MicInputLevelController.cpp
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
)
target_include_directories(mic_input_level_controller_test PRIVATE src tests)
target_link_libraries(mic_input_level_controller_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME mic_input_level_controller_test COMMAND mic_input_level_controller_test)
set_tests_properties(mic_input_level_controller_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# #5958: production CHAIN visibility under injected route notices; no sockets.
add_executable(client_chain_audio_path_test
    tests/client_chain_audio_path_test.cpp
    src/gui/ClientChainApplet.cpp
    src/gui/ClientChainWidget.cpp
    src/gui/ClientRxChainWidget.cpp
)
target_include_directories(client_chain_audio_path_test PRIVATE src tests)
target_link_libraries(client_chain_audio_path_test PRIVATE
    aetherdesktop_support Qt6::Widgets)
add_test(NAME client_chain_audio_path_test COMMAND client_chain_audio_path_test)
set_tests_properties(client_chain_audio_path_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

# Local Qt dialog + injected uploader callbacks; no radio connection or peer.
add_executable(firmware_close_dialog_test
    tests/firmware_close_dialog_test.cpp
    src/gui/UpdatesWindow.cpp
    src/gui/FirmwareUpdateCard.cpp
    src/gui/CanonPrompt.cpp
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_canon_window>
)
target_include_directories(firmware_close_dialog_test PRIVATE src tests)
target_link_libraries(firmware_close_dialog_test PRIVATE
    aetherdesktop_support aethercore Qt6::Widgets Qt6::Network Qt6::Test)
set_target_properties(firmware_close_dialog_test PROPERTIES AUTOMOC ON)
add_test(NAME firmware_close_dialog_test COMMAND firmware_close_dialog_test)
set_tests_properties(firmware_close_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)


# #5778: production dialog with injected capability/connection state; no sockets or peers.
add_executable(flex_control_visibility_test
    tests/flex_control_visibility_test.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_rtl_receiver_settings_widget>
    $<TARGET_OBJECTS:aether_test_ntp_sources_page>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog_peripherals>
    $<TARGET_OBJECTS:aether_test_passive_amp_settings_widget>
    $<TARGET_OBJECTS:aether_test_antenna_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_tuner_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_power_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_kxpa100_advanced_widget>
    $<TARGET_OBJECTS:aether_test_kat500_advanced_widget>  # Kat500Model links through aetherdesktop_support -> aethercore
    $<TARGET_OBJECTS:aether_test_kpa500_advanced_widget>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_kiwi_public_receiver_picker>
    src/gui/GuardedSlider.h
)
target_include_directories(flex_control_visibility_test PRIVATE src tests)
target_link_libraries(flex_control_visibility_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME flex_control_visibility_test COMMAND flex_control_visibility_test)
set_tests_properties(flex_control_visibility_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# Radio Setup pages must not show a parentless widget while building (macOS focus steal).
add_executable(radio_setup_no_transient_window_test
    tests/radio_setup_no_transient_window_test.cpp
    src/gui/ClientEqOutputFader.cpp
    src/gui/ShackSwitchApplet.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_rtl_receiver_settings_widget>
    $<TARGET_OBJECTS:aether_test_ntp_sources_page>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog_peripherals>
    $<TARGET_OBJECTS:aether_test_passive_amp_settings_widget>
    $<TARGET_OBJECTS:aether_test_antenna_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_tuner_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_power_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_kxpa100_advanced_widget>
    $<TARGET_OBJECTS:aether_test_kat500_advanced_widget>  # Kat500Model links through aetherdesktop_support -> aethercore
    $<TARGET_OBJECTS:aether_test_kpa500_advanced_widget>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_kiwi_public_receiver_picker>
    src/gui/GuardedSlider.h
)
target_include_directories(radio_setup_no_transient_window_test PRIVATE src tests)
target_link_libraries(radio_setup_no_transient_window_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME radio_setup_no_transient_window_test COMMAND radio_setup_no_transient_window_test)
set_tests_properties(radio_setup_no_transient_window_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)


# #5507: the production Radio Setup dialog against a backend that reports no
# region, driven by RadioDelta over the real IRadioBackend::radioChanged route.
# Same target shape as flex_control_visibility_test above — no sockets, no peers.
# $<TARGET_OBJECTS:aether_test_resources> (resources.qrc, see "Shared GUI and
# theme objects" at the top of this file) is what puts :/themes/default-dark.json
# and :/themes/default-light.json in this binary. Without it ThemeManager still resolves color.accent.bright --
# ThemeSeedGenerated.cpp compiles the dark values in -- but scanAvailableThemes()
# finds nothing in :/themes/, so availableThemes() is empty and setActiveTheme()
# cannot switch. #5857's slot switches the theme and reads the colour back, which
# is the only assertion that can see a widget that is tracked but carries no
# token to re-resolve.
add_executable(radio_setup_region_field_test
    tests/radio_setup_region_field_test.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_rtl_receiver_settings_widget>
    $<TARGET_OBJECTS:aether_test_ntp_sources_page>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog_peripherals>
    $<TARGET_OBJECTS:aether_test_passive_amp_settings_widget>
    $<TARGET_OBJECTS:aether_test_antenna_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_tuner_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_power_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_kxpa100_advanced_widget>
    $<TARGET_OBJECTS:aether_test_kat500_advanced_widget>  # Kat500Model links through aetherdesktop_support -> aethercore
    $<TARGET_OBJECTS:aether_test_kpa500_advanced_widget>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_kiwi_public_receiver_picker>
    src/gui/GuardedSlider.h
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(radio_setup_region_field_test PRIVATE src tests)
target_link_libraries(radio_setup_region_field_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME radio_setup_region_field_test COMMAND radio_setup_region_field_test)
set_tests_properties(radio_setup_region_field_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

add_executable(radio_setup_operations_test
    tests/radio_setup_operations_test.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog>
    $<TARGET_OBJECTS:aether_test_tx_band_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_rtl_receiver_settings_widget>
    $<TARGET_OBJECTS:aether_test_ntp_sources_page>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog_peripherals>
    $<TARGET_OBJECTS:aether_test_passive_amp_settings_widget>
    $<TARGET_OBJECTS:aether_test_antenna_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_tuner_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_power_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_kxpa100_advanced_widget>
    $<TARGET_OBJECTS:aether_test_kat500_advanced_widget>
    $<TARGET_OBJECTS:aether_test_kpa500_advanced_widget>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_kiwi_public_receiver_picker>
    src/gui/GuardedSlider.h
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(radio_setup_operations_test PRIVATE src tests)
target_link_libraries(radio_setup_operations_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME radio_setup_operations_test COMMAND radio_setup_operations_test)
set_tests_properties(radio_setup_operations_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# #5896: RadioSetupDialog's caption labels and line edits across a LIVE theme
# switch.  Same target shape as radio_setup_region_field_test above, plus
# aether_test_resources: without :/themes/ compiled in, ThemeSeedGenerated.cpp
# still resolves every token so a construction-time reading succeeds, but
# availableThemes() is empty and setActiveTheme() has nothing to switch to --
# and the switch is the only thing that can see this defect.
add_executable(radio_setup_label_theme_token_test
    tests/radio_setup_label_theme_token_test.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_rtl_receiver_settings_widget>
    $<TARGET_OBJECTS:aether_test_ntp_sources_page>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog_peripherals>
    $<TARGET_OBJECTS:aether_test_passive_amp_settings_widget>
    $<TARGET_OBJECTS:aether_test_antenna_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_tuner_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_power_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_kxpa100_advanced_widget>
    $<TARGET_OBJECTS:aether_test_kat500_advanced_widget>  # Kat500Model links through aetherdesktop_support -> aethercore
    $<TARGET_OBJECTS:aether_test_kpa500_advanced_widget>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_kiwi_public_receiver_picker>
    src/gui/GuardedSlider.h
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(radio_setup_label_theme_token_test PRIVATE src tests)
target_link_libraries(radio_setup_label_theme_token_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME radio_setup_label_theme_token_test COMMAND radio_setup_label_theme_token_test)
set_tests_properties(radio_setup_label_theme_token_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

add_executable(radio_setup_window_size_test
    tests/radio_setup_window_size_test.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_rtl_receiver_settings_widget>
    $<TARGET_OBJECTS:aether_test_ntp_sources_page>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog_peripherals>
    $<TARGET_OBJECTS:aether_test_passive_amp_settings_widget>
    $<TARGET_OBJECTS:aether_test_antenna_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_tuner_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_power_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_kxpa100_advanced_widget>
    $<TARGET_OBJECTS:aether_test_kat500_advanced_widget>  # Kat500Model links through aetherdesktop_support -> aethercore
    $<TARGET_OBJECTS:aether_test_kpa500_advanced_widget>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_kiwi_public_receiver_picker>
    src/gui/GuardedSlider.h
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(radio_setup_window_size_test PRIVATE src tests)
target_link_libraries(radio_setup_window_size_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME radio_setup_window_size_test COMMAND radio_setup_window_size_test)
set_tests_properties(radio_setup_window_size_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

add_executable(radio_setup_pair_grid_test
    tests/radio_setup_pair_grid_test.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_rtl_receiver_settings_widget>
    $<TARGET_OBJECTS:aether_test_ntp_sources_page>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog_peripherals>
    $<TARGET_OBJECTS:aether_test_passive_amp_settings_widget>
    $<TARGET_OBJECTS:aether_test_antenna_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_tuner_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_power_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_kxpa100_advanced_widget>
    $<TARGET_OBJECTS:aether_test_kat500_advanced_widget>  # Kat500Model links through aetherdesktop_support -> aethercore
    $<TARGET_OBJECTS:aether_test_kpa500_advanced_widget>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_kiwi_public_receiver_picker>
    src/gui/GuardedSlider.h
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(radio_setup_pair_grid_test PRIVATE src tests)
target_link_libraries(radio_setup_pair_grid_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME radio_setup_pair_grid_test COMMAND radio_setup_pair_grid_test)
set_tests_properties(radio_setup_pair_grid_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# #5637 §3: Radio Setup's Max Power field. A watt ceiling from the backend's
# txPowerBands (HL2) reads W once reported (nothing before), read-only with an
# accessible reason where there is no command plane to write it; the Flex path
# is unchanged from main (editable, same write; unit not asserted). Same
# target shape as radio_setup_region_field_test; the HL2 backend is built
# through rebuildBackendForTest() and never connected -- no socket.
add_executable(radio_setup_max_power_field_test
    tests/radio_setup_max_power_field_test.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_rtl_receiver_settings_widget>
    $<TARGET_OBJECTS:aether_test_ntp_sources_page>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog_peripherals>
    $<TARGET_OBJECTS:aether_test_passive_amp_settings_widget>
    $<TARGET_OBJECTS:aether_test_antenna_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_tuner_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_power_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_kxpa100_advanced_widget>
    $<TARGET_OBJECTS:aether_test_kat500_advanced_widget>  # Kat500Model links through aetherdesktop_support -> aethercore
    $<TARGET_OBJECTS:aether_test_kpa500_advanced_widget>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_kiwi_public_receiver_picker>
    src/gui/GuardedSlider.h
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(radio_setup_max_power_field_test PRIVATE src tests)
target_link_libraries(radio_setup_max_power_field_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME radio_setup_max_power_field_test COMMAND radio_setup_max_power_field_test)
set_tests_properties(radio_setup_max_power_field_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# Radio Setup's Transmit timing fields on the production dialog: dimmed with
# an announced reason, and silent, on a connected radio with no command plane;
# the SDK's `interlock` timing text with one. Injected backend; no socket.
add_executable(radio_setup_tx_timing_fields_test
    tests/radio_setup_tx_timing_fields_test.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_rtl_receiver_settings_widget>
    $<TARGET_OBJECTS:aether_test_ntp_sources_page>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog_peripherals>
    $<TARGET_OBJECTS:aether_test_passive_amp_settings_widget>
    $<TARGET_OBJECTS:aether_test_antenna_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_tuner_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_power_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_kxpa100_advanced_widget>
    $<TARGET_OBJECTS:aether_test_kat500_advanced_widget>  # Kat500Model links through aetherdesktop_support -> aethercore
    $<TARGET_OBJECTS:aether_test_kpa500_advanced_widget>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_kiwi_public_receiver_picker>
    src/gui/GuardedSlider.h
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(radio_setup_tx_timing_fields_test PRIVATE src tests)
target_link_libraries(radio_setup_tx_timing_fields_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME radio_setup_tx_timing_fields_test COMMAND radio_setup_tx_timing_fields_test)
set_tests_properties(radio_setup_tx_timing_fields_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# Radio Setup's Record Mode pair on a connected radio with no command plane:
# Radio Side dimmed with an announced reason, Client Side shown in effect, and
# the saved RecordingMode never written (re-read from disk). Flex path
# unchanged. Injected backend; no socket.
add_executable(radio_setup_recording_mode_dim_test
    tests/radio_setup_recording_mode_dim_test.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_rtl_receiver_settings_widget>
    $<TARGET_OBJECTS:aether_test_ntp_sources_page>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog_peripherals>
    $<TARGET_OBJECTS:aether_test_passive_amp_settings_widget>
    $<TARGET_OBJECTS:aether_test_antenna_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_tuner_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_power_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_kxpa100_advanced_widget>
    $<TARGET_OBJECTS:aether_test_kat500_advanced_widget>  # Kat500Model links through aetherdesktop_support -> aethercore
    $<TARGET_OBJECTS:aether_test_kpa500_advanced_widget>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_kiwi_public_receiver_picker>
    src/gui/GuardedSlider.h
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(radio_setup_recording_mode_dim_test PRIVATE src tests)
target_link_libraries(radio_setup_recording_mode_dim_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME radio_setup_recording_mode_dim_test COMMAND radio_setup_recording_mode_dim_test)
set_tests_properties(radio_setup_recording_mode_dim_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# Radio Setup's Headphone row on a connected radio with no command plane:
# dimmed with an announced reason on the real HL2 and ANAN capabilities, Line
# Out live on ANAN (it declares one), Flex (Demo) unchanged, and the dimmed
# rows rendered in the unavailable token under both themes. Injected backend;
# no socket.
add_executable(radio_setup_headphone_output_gate_test
    tests/radio_setup_headphone_output_gate_test.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_rtl_receiver_settings_widget>
    $<TARGET_OBJECTS:aether_test_ntp_sources_page>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog_peripherals>
    $<TARGET_OBJECTS:aether_test_passive_amp_settings_widget>
    $<TARGET_OBJECTS:aether_test_antenna_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_tuner_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_power_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_kxpa100_advanced_widget>
    $<TARGET_OBJECTS:aether_test_kat500_advanced_widget>  # Kat500Model links through aetherdesktop_support -> aethercore
    $<TARGET_OBJECTS:aether_test_kpa500_advanced_widget>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_kiwi_public_receiver_picker>
    src/gui/GuardedSlider.h
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(radio_setup_headphone_output_gate_test PRIVATE src tests)
target_link_libraries(radio_setup_headphone_output_gate_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME radio_setup_headphone_output_gate_test COMMAND radio_setup_headphone_output_gate_test)
set_tests_properties(radio_setup_headphone_output_gate_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# HL2 Hardware page: a suggested codec or filter board is labeled; choosing stores it (#6806).
# Injected hl2 extension backend; no socket and no radio.
add_executable(hl2_codec_suggestion_dialog_test
    tests/hl2_codec_suggestion_dialog_test.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_rtl_receiver_settings_widget>
    $<TARGET_OBJECTS:aether_test_ntp_sources_page>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog_peripherals>
    $<TARGET_OBJECTS:aether_test_passive_amp_settings_widget>
    $<TARGET_OBJECTS:aether_test_antenna_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_tuner_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_power_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_kxpa100_advanced_widget>
    $<TARGET_OBJECTS:aether_test_kat500_advanced_widget>  # Kat500Model links through aetherdesktop_support -> aethercore
    $<TARGET_OBJECTS:aether_test_kpa500_advanced_widget>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_kiwi_public_receiver_picker>
    src/gui/GuardedSlider.h
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(hl2_codec_suggestion_dialog_test PRIVATE src tests)
target_link_libraries(hl2_codec_suggestion_dialog_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME hl2_codec_suggestion_dialog_test COMMAND hl2_codec_suggestion_dialog_test)
set_tests_properties(hl2_codec_suggestion_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# HL2 Hardware page: the IO board status is read on demand and shown read-only (#6702).
# Injected hl2 extension backend; no socket and no radio.
add_executable(hl2_ioboard_status_dialog_test
    tests/hl2_ioboard_status_dialog_test.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_rtl_receiver_settings_widget>
    $<TARGET_OBJECTS:aether_test_ntp_sources_page>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog_peripherals>
    $<TARGET_OBJECTS:aether_test_passive_amp_settings_widget>
    $<TARGET_OBJECTS:aether_test_antenna_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_tuner_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_power_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_kxpa100_advanced_widget>
    $<TARGET_OBJECTS:aether_test_kat500_advanced_widget>  # Kat500Model links through aetherdesktop_support -> aethercore
    $<TARGET_OBJECTS:aether_test_kpa500_advanced_widget>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_kiwi_public_receiver_picker>
    src/gui/GuardedSlider.h
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(hl2_ioboard_status_dialog_test PRIVATE src tests)
target_link_libraries(hl2_ioboard_status_dialog_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME hl2_ioboard_status_dialog_test COMMAND hl2_ioboard_status_dialog_test)
set_tests_properties(hl2_ioboard_status_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# Recorded status and injected command/reply sinks; no synthetic radio or sockets.
add_executable(tune_output_control_test tests/tune_output_control_test.cpp)
target_include_directories(tune_output_control_test PRIVATE src tests)
target_link_libraries(tune_output_control_test PRIVATE aethercore Qt6::Core)
add_test(NAME tune_output_control_test COMMAND tune_output_control_test)
set_tests_properties(tune_output_control_test PROPERTIES LABELS "headless")

# Socket-free Flex nickname encoding and production Radio Setup editing.
add_executable(radio_nickname_test
    tests/radio_nickname_test.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog>
    $<TARGET_OBJECTS:aether_test_rtl_receiver_settings_widget>
    $<TARGET_OBJECTS:aether_test_ntp_sources_page>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog_peripherals>
    $<TARGET_OBJECTS:aether_test_passive_amp_settings_widget>
    $<TARGET_OBJECTS:aether_test_antenna_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_tuner_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_power_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_kpa500_advanced_widget>
    $<TARGET_OBJECTS:aether_test_kat500_advanced_widget>
    $<TARGET_OBJECTS:aether_test_kxpa100_advanced_widget>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_kiwi_public_receiver_picker>
    src/gui/GuardedSlider.h
    $<TARGET_OBJECTS:aether_test_resources>
)
# MainWindow's status-bar consumers have no socket-free construction seam.
target_compile_definitions(radio_nickname_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(radio_nickname_test PRIVATE src tests)
target_link_libraries(radio_nickname_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME radio_nickname_test COMMAND radio_nickname_test)
set_tests_properties(radio_nickname_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# Production TX Band Settings column with injected replies/status, the
# window's canon workspace shape and geometry key, and the open table following
# the radio's band values and TX profile; no sockets.
add_executable(tune_output_dialog_test
    tests/tune_output_dialog_test.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_tx_band_dialog>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(tune_output_dialog_test PRIVATE src tests)
target_link_libraries(tune_output_dialog_test PRIVATE aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME tune_output_dialog_test COMMAND tune_output_dialog_test)
set_tests_properties(tune_output_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# Icom RC-28 Button Mapping on the production window: canon chrome with the
# resizer and saved geometry of a tool window, an opaque log menu, and the
# mapping fields it reads and writes. No encoder or device; no socket.
if(HIDAPI_FOUND)
    add_executable(rc28_mapping_dialog_test
        tests/rc28_mapping_dialog_test.cpp
        $<TARGET_OBJECTS:aether_test_canon_window>
        src/gui/RC28MappingDialog.cpp
        $<TARGET_OBJECTS:aether_test_frameless_resizer>
        $<TARGET_OBJECTS:aether_test_resources>
    )
    target_include_directories(rc28_mapping_dialog_test PRIVATE src tests)
    target_link_libraries(rc28_mapping_dialog_test PRIVATE aetherdesktop_support Qt6::Widgets Qt6::Test)
    add_test(NAME rc28_mapping_dialog_test COMMAND rc28_mapping_dialog_test)
    set_tests_properties(rc28_mapping_dialog_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
endif()

# Radio Setup's Show TX in Waterfall button on the production dialog: a click
# sets the model where the backend declares the client owns the flag (HL2) and
# sends the wire text everywhere else. Real backends, never connected; no socket.
add_executable(radio_setup_show_tx_waterfall_test
    tests/radio_setup_show_tx_waterfall_test.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog>
    $<TARGET_OBJECTS:aether_test_rtl_receiver_settings_widget>
    $<TARGET_OBJECTS:aether_test_ntp_sources_page>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog_peripherals>
    $<TARGET_OBJECTS:aether_test_passive_amp_settings_widget>
    $<TARGET_OBJECTS:aether_test_antenna_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_tuner_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_power_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_kxpa100_advanced_widget>
    $<TARGET_OBJECTS:aether_test_kat500_advanced_widget>  # Kat500Model links through aetherdesktop_support -> aethercore
    $<TARGET_OBJECTS:aether_test_kpa500_advanced_widget>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_kiwi_public_receiver_picker>
    src/gui/GuardedSlider.h
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(radio_setup_show_tx_waterfall_test PRIVATE src tests)
target_link_libraries(radio_setup_show_tx_waterfall_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME radio_setup_show_tx_waterfall_test COMMAND radio_setup_show_tx_waterfall_test)
set_tests_properties(radio_setup_show_tx_waterfall_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)


add_executable(zip_archive_test
    tests/zip_archive_test.cpp
    src/core/ZipArchive.cpp
)
target_include_directories(zip_archive_test PRIVATE src)
target_link_libraries(zip_archive_test PRIVATE Qt6::Core)
if (USE_SYSTEM_ZLIB)
    target_link_libraries(zip_archive_test PRIVATE PkgConfig::zlib)
else()
    target_link_libraries(zip_archive_test PRIVATE zlibstatic)
endif()
add_test(NAME zip_archive_test COMMAND zip_archive_test)

add_executable(legacy_waveform_package_test
    tests/legacy_waveform_package_test.cpp
    src/core/LegacyWaveformPackage.cpp
    src/core/ZipArchive.cpp
)
target_include_directories(legacy_waveform_package_test PRIVATE src)
target_link_libraries(legacy_waveform_package_test PRIVATE Qt6::Core)
if (USE_SYSTEM_ZLIB)
    target_link_libraries(legacy_waveform_package_test PRIVATE PkgConfig::zlib)
else()
    target_link_libraries(legacy_waveform_package_test PRIVATE zlibstatic)
endif()
add_test(NAME legacy_waveform_package_test COMMAND legacy_waveform_package_test)

# Remote-session predicates (bandwidth defaults; IP Configuration), header-only.
add_executable(remote_session_test tests/remote_session_test.cpp)
target_include_directories(remote_session_test PRIVATE src)
target_link_libraries(remote_session_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME remote_session_test COMMAND remote_session_test)

# Tailscale-interface check for IP Configuration's gate, injected interfaces.
add_executable(tailscale_interface_test tests/tailscale_interface_test.cpp)
target_include_directories(tailscale_interface_test PRIVATE src)
target_link_libraries(tailscale_interface_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME tailscale_interface_test COMMAND tailscale_interface_test)

# In-radio tailnet shim client: wire parsing and request bodies, socket-free.
add_executable(tailnet_shim_client_test
    tests/tailnet_shim_client_test.cpp
    src/core/TailnetShimClient.cpp
    src/core/TailnetShimTokenStore.cpp   # built without HAVE_KEYCHAIN: the session store
    src/core/TailnetShimDownloader.cpp
    src/core/TailnetLinkTelemetry.cpp
)
target_include_directories(tailnet_shim_client_test PRIVATE src)
target_link_libraries(tailnet_shim_client_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME tailnet_shim_client_test COMMAND tailnet_shim_client_test)

# The radio health agent: the bundled package matches its pin and is a valid
# legacy waveform; its readout parses, refuses and summarizes. Socket-free;
# writes only to a QTemporaryDir.
add_executable(radio_health_client_test
    tests/radio_health_client_test.cpp
    src/core/RadioHealthClient.cpp
    src/core/LegacyWaveformPackage.cpp
    src/core/ZipArchive.cpp
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(radio_health_client_test PRIVATE src)
target_link_libraries(radio_health_client_test PRIVATE Qt6::Core Qt6::Network)
if (USE_SYSTEM_ZLIB)
    target_link_libraries(radio_health_client_test PRIVATE PkgConfig::zlib)
else()
    target_link_libraries(radio_health_client_test PRIVATE zlibstatic)
endif()
add_test(NAME radio_health_client_test COMMAND radio_health_client_test)

# The AetherGPS sky view's gpsd client (tools/aether-gps): SKY satellites
# parse and are bounded, DOP-only SKY and other classes are refused,
# constellations follow gnssid or gpsd's PRN ranges, the stream reassembles
# split lines and survives an overlong one, and only LAN or tailnet addresses
# are tried. The bundled packages match their pins and the legacy one is a
# valid waveform. Socket-free; writes only to a QTemporaryDir.
add_executable(gpsd_sky_client_test
    tests/gpsd_sky_client_test.cpp
    src/core/GpsdSkyClient.cpp
    src/core/AetherGpsPackage.cpp
    src/core/LegacyWaveformPackage.cpp
    src/core/ZipArchive.cpp
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(gpsd_sky_client_test PRIVATE src)
target_link_libraries(gpsd_sky_client_test PRIVATE Qt6::Core Qt6::Network)
if (USE_SYSTEM_ZLIB)
    target_link_libraries(gpsd_sky_client_test PRIVATE PkgConfig::zlib)
else()
    target_link_libraries(gpsd_sky_client_test PRIVATE zlibstatic)
endif()
add_test(NAME gpsd_sky_client_test COMMAND gpsd_sky_client_test)

# Whether a spot feed's mark is ahead of the receiver, and the re-seed (#7667).
# Header-only.
add_executable(radio_agent_feed_mark_test
    tests/radio_agent_feed_mark_test.cpp
)
target_include_directories(radio_agent_feed_mark_test PRIVATE src)
target_link_libraries(radio_agent_feed_mark_test PRIVATE Qt6::Core)
add_test(NAME radio_agent_feed_mark_test
    COMMAND radio_agent_feed_mark_test)

# The WSPR receiver on the radio (tools/wspr-agent): status and settings
# JSON parse and are bounded, the settings body round-trips, a spot becomes
# a SpotHub DxSpot, only LAN or tailnet addresses are tried, and the bundled
# package matches its pin. Socket-free; writes only to a QTemporaryDir.
add_executable(wspr_agent_test
    tests/wspr_agent_test.cpp
    src/core/WsprAgent.cpp
    src/core/LegacyWaveformPackage.cpp
    src/core/ZipArchive.cpp
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(wspr_agent_test PRIVATE src)
target_link_libraries(wspr_agent_test PRIVATE Qt6::Core Qt6::Network)
if (USE_SYSTEM_ZLIB)
    target_link_libraries(wspr_agent_test PRIVATE PkgConfig::zlib)
else()
    target_link_libraries(wspr_agent_test PRIVATE zlibstatic)
endif()
add_test(NAME wspr_agent_test COMMAND wspr_agent_test)

# The FT8 receiver on the radio (tools/ft8-agent): its status and settings
# JSON parse, malformed replies are refused, another agent's status is
# refused outright, the settings body round-trips, and each bundled package
# matches its pin. Socket-free; writes only to a QTemporaryDir.
add_executable(ft8_agent_test
    tests/ft8_agent_test.cpp
    src/core/Ft8Agent.cpp
    src/core/LegacyWaveformPackage.cpp
    src/core/ZipArchive.cpp
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(ft8_agent_test PRIVATE src)
target_link_libraries(ft8_agent_test PRIVATE Qt6::Core Qt6::Network)
if (USE_SYSTEM_ZLIB)
    target_link_libraries(ft8_agent_test PRIVATE PkgConfig::zlib)
else()
    target_link_libraries(ft8_agent_test PRIVATE zlibstatic)
endif()
add_test(NAME ft8_agent_test COMMAND ft8_agent_test)

# The FT8 and WSPR receivers' Configure windows and their DAX CHANNEL chooser:
# capacity-limited list, an unoffered saved channel kept through Apply, held
# channels labeled, the FT8 bound-channel line, closing with the session.
# Socket-free: the demo radio connects in process and has no address.
add_executable(receiver_configure_window_test
    tests/receiver_configure_window_test.cpp
    src/gui/Ft8ConfigureWindow.cpp
    src/gui/WsprConfigureWindow.cpp
    src/gui/ReceiverDaxCombo.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(receiver_configure_window_test PRIVATE src tests)
target_link_libraries(receiver_configure_window_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network)
set_target_properties(receiver_configure_window_test PROPERTIES AUTOMOC ON)
add_test(NAME receiver_configure_window_test COMMAND receiver_configure_window_test)
set_tests_properties(receiver_configure_window_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 60)

# The Remote Access sign-in QR code: encodes the URL scannably (quiet zone,
# finder patterns, theme-invariant colors), socket-free.
add_executable(qr_code_image_test
    tests/qr_code_image_test.cpp
    src/gui/QrCodeImage.cpp
)
target_include_directories(qr_code_image_test PRIVATE src)
target_link_libraries(qr_code_image_test PRIVATE Qt6::Core Qt6::Gui aether_qrcodegen)
add_test(NAME qr_code_image_test COMMAND qr_code_image_test)

# Pins the filter-before-merge invariant on the license-class-aware overload
# of BandPlanManager::contiguousRegionsForBand (PR #3050, closing #2649). (#3060)
add_executable(band_plan_license_filter_test
    tests/band_plan_license_filter_test.cpp
    src/models/BandPlanManager.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(band_plan_license_filter_test PRIVATE src)
target_link_libraries(band_plan_license_filter_test PRIVATE Qt6::Core Qt6::Gui)
add_test(NAME band_plan_license_filter_test COMMAND band_plan_license_filter_test)

add_executable(band_plan_zoom_test
    tests/band_plan_zoom_test.cpp
    src/models/BandPlanManager.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(band_plan_zoom_test PRIVATE src)
target_link_libraries(band_plan_zoom_test PRIVATE Qt6::Core Qt6::Gui)
add_test(NAME band_plan_zoom_test COMMAND band_plan_zoom_test)

add_executable(kiwisdr_dx_spots_test
    tests/kiwisdr_dx_spots_test.cpp
    src/models/BandPlanManager.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(kiwisdr_dx_spots_test PRIVATE src tests)
target_link_libraries(kiwisdr_dx_spots_test PRIVATE Qt6::Core Qt6::Gui)
add_test(NAME kiwisdr_dx_spots_test COMMAND kiwisdr_dx_spots_test)

add_executable(biquad_test
    tests/biquad_test.cpp
    src/core/Biquad.cpp
    src/core/StereoBiquad.cpp
)
target_include_directories(biquad_test PRIVATE src)
add_test(NAME biquad_test COMMAND biquad_test)


# Socket/device-free tests of the real optional wrappers. The local C API
# substitutes only apply half-gain and expose sample counts; these tests do
# not load a downloaded model, SDK pack or GPU and do not claim inference.
# Needs only the DeepFilterNet header: nr_test_df_api.cpp stands in for the
# library, so this also runs when ENABLE_DFNR is OFF. Source packages may omit it.
if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/deepfilter/include/deep_filter.h")
    add_library(nr_test_nvafx_api SHARED tests/nr_test_nvafx_api.cpp)
    set_target_properties(nr_test_nvafx_api PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
    add_executable(nr_rate_domain_test
        tests/nr_rate_domain_test.cpp
        tests/nr_test_df_api.cpp
        src/core/DeepFilterFilter.cpp
        src/core/NvidiaAfxFilter.cpp
        src/core/Resampler.cpp
    )
    target_compile_definitions(nr_rate_domain_test PRIVATE HAVE_DFNR HAVE_NVIDIA_AFX)
    target_include_directories(nr_rate_domain_test PRIVATE
        src third_party/deepfilter/include third_party/r8brain)
    target_link_libraries(nr_rate_domain_test PRIVATE Qt6::Core ${CMAKE_DL_LIBS})
    set_target_properties(nr_rate_domain_test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/nr-rate-domain-tests")
    add_dependencies(nr_rate_domain_test nr_test_nvafx_api)
    add_test(NAME nr_rate_domain_test
        COMMAND nr_rate_domain_test $<TARGET_FILE:nr_test_nvafx_api>)
endif()

if(ENABLE_SPECBLEACH)
    add_executable(specbleach_rate_domain_test
        tests/specbleach_rate_domain_test.cpp
        src/core/SpecbleachFilter.cpp
        src/core/dsp/FftwPlannerLock.cpp
        ${SPECBLEACH_SOURCES}
    )
    target_compile_definitions(specbleach_rate_domain_test PRIVATE HAVE_SPECBLEACH)
    target_include_directories(specbleach_rate_domain_test PRIVATE src
        third_party/libspecbleach/include third_party/libspecbleach/src
        ${FFTW3_INCLUDE_DIRS} ${FFTW3_H_DIR})
    target_link_libraries(specbleach_rate_domain_test PRIVATE Qt6::Core ${FFTW3F_LIB})
    if(MSVC AND SPECBLEACH_STATIC_LIB)
        add_dependencies(specbleach_rate_domain_test specbleach_build)
        target_link_libraries(specbleach_rate_domain_test PRIVATE ${SPECBLEACH_STATIC_LIB})
    endif()
    add_test(NAME specbleach_rate_domain_test COMMAND specbleach_rate_domain_test)
endif()

# #5443: pin the shared wait helpers with controlled signal and worker delivery.
add_executable(test_event_loop_test tests/test_event_loop_test.cpp)
target_link_libraries(test_event_loop_test PRIVATE Qt6::Core Qt6::Test)
add_test(NAME test_event_loop_test COMMAND test_event_loop_test)
set_tests_properties(test_event_loop_test PROPERTIES TIMEOUT 25)

# Just the voice fixture — linking the full resources.qrc pulled 5.8 MB of
# application assets into a unit test to reach one 458 KB WAV (PR #4689 review).
qt_add_resources(RNNOISE_FILTER_TEST_RESOURCES tests/rnnoise_filter_test.qrc)
add_executable(rnnoise_filter_test
    tests/rnnoise_filter_test.cpp
    ${RNNOISE_FILTER_TEST_RESOURCES}
)
target_link_libraries(rnnoise_filter_test PRIVATE aethercore Qt6::Core)
add_test(NAME rnnoise_filter_test COMMAND rnnoise_filter_test)

add_executable(opus_tx_pacer_test
    tests/opus_tx_pacer_test.cpp
    src/core/backends/flex/OpusTxPacer.cpp
    $<TARGET_OBJECTS:aether_test_tx_coordinator>
)
target_include_directories(opus_tx_pacer_test PRIVATE src)
target_link_libraries(opus_tx_pacer_test PRIVATE Qt6::Core)
add_test(NAME opus_tx_pacer_test COMMAND opus_tx_pacer_test)

add_executable(adaptive_filter_test
    tests/adaptive_filter_test.cpp
    src/core/OccupiedRegion.cpp
)
target_include_directories(adaptive_filter_test PRIVATE src)
target_link_libraries(adaptive_filter_test PRIVATE Qt6::Core)
add_test(NAME adaptive_filter_test COMMAND adaptive_filter_test)

add_executable(waveform_scope_model_test
    tests/waveform_scope_model_test.cpp
    src/gui/WaveformScopeModel.cpp
)
target_include_directories(waveform_scope_model_test PRIVATE src)
target_link_libraries(waveform_scope_model_test PRIVATE Qt6::Core)
add_test(NAME waveform_scope_model_test COMMAND waveform_scope_model_test)

# Inspect the actual scope's platform accessibility interface without a GPU.
add_executable(waveform_scope_accessibility_test
    tests/waveform_scope_accessibility_test.cpp
    src/gui/WaveformScopeModel.cpp
    src/gui/WaveformWidget.cpp
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(waveform_scope_accessibility_test PRIVATE src)
target_link_libraries(waveform_scope_accessibility_test PRIVATE aetherdesktop_support Qt6::Test)
add_test(NAME waveform_scope_accessibility_test COMMAND waveform_scope_accessibility_test)
set_tests_properties(waveform_scope_accessibility_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Engine-level test: drives AdaptiveFilterEngine::processFrame through a real
# SliceModel (signals only, no radio) with monotonic timestamps — covers the
# wall-clock pacing / send-throttle / QSO-handoff logic the measurement test
# can't reach. Both AdaptiveFilterEngine and SliceModel are Q_OBJECT (AUTOMOC).
add_executable(adaptive_engine_test
    tests/adaptive_engine_test.cpp
    src/core/AdaptiveFilterEngine.cpp
    src/core/OccupiedRegion.cpp
    $<TARGET_OBJECTS:aether_test_slice_model>
    $<TARGET_OBJECTS:aether_test_digital_voice_mode_registry>
    src/core/KiwiSdrProtocol.cpp
)
target_include_directories(adaptive_engine_test PRIVATE src)
target_link_libraries(adaptive_engine_test PRIVATE Qt6::Core)
set_target_properties(adaptive_engine_test PROPERTIES AUTOMOC ON)
add_test(NAME adaptive_engine_test COMMAND adaptive_engine_test)

add_executable(kiwi_sdr_protocol_test
    tests/kiwi_sdr_protocol_test.cpp
    src/core/KiwiSdrProtocol.cpp
)
target_include_directories(kiwi_sdr_protocol_test PRIVATE src)
target_link_libraries(kiwi_sdr_protocol_test PRIVATE Qt6::Core)
add_test(NAME kiwi_sdr_protocol_test COMMAND kiwi_sdr_protocol_test)

add_executable(kiwi_sdr_waterfall_scale_test
    tests/kiwi_sdr_waterfall_scale_test.cpp
    src/core/KiwiSdrProtocol.cpp
)
target_include_directories(kiwi_sdr_waterfall_scale_test PRIVATE src)
target_link_libraries(kiwi_sdr_waterfall_scale_test PRIVATE Qt6::Core)
add_test(NAME kiwi_sdr_waterfall_scale_test
         COMMAND kiwi_sdr_waterfall_scale_test)

add_executable(kiwi_sdr_manager_password_test
    tests/kiwi_sdr_manager_password_test.cpp
)
target_include_directories(kiwi_sdr_manager_password_test PRIVATE src)
target_link_libraries(kiwi_sdr_manager_password_test PRIVATE
    aethercore Qt6::Core Qt6::Test)
set_target_properties(kiwi_sdr_manager_password_test PROPERTIES AUTOMOC ON)
add_test(NAME kiwi_sdr_manager_password_test
         COMMAND kiwi_sdr_manager_password_test)

add_executable(kiwi_sdr_manager_csv_test
    tests/kiwi_sdr_manager_csv_test.cpp
)
target_include_directories(kiwi_sdr_manager_csv_test PRIVATE src)
target_link_libraries(kiwi_sdr_manager_csv_test PRIVATE
    aethercore Qt6::Core Qt6::Test)
set_target_properties(kiwi_sdr_manager_csv_test PROPERTIES AUTOMOC ON)
add_test(NAME kiwi_sdr_manager_csv_test COMMAND kiwi_sdr_manager_csv_test)

add_executable(kiwi_sdr_manager_family_test
    tests/kiwi_sdr_manager_family_test.cpp
)
target_include_directories(kiwi_sdr_manager_family_test PRIVATE src)
target_link_libraries(kiwi_sdr_manager_family_test PRIVATE
    aethercore Qt6::Core Qt6::Test)
set_target_properties(kiwi_sdr_manager_family_test PROPERTIES AUTOMOC ON)
add_test(NAME kiwi_sdr_manager_family_test
         COMMAND kiwi_sdr_manager_family_test)

# Socket-free client command-order test; transport is injected, no peer.
add_executable(kiwi_sdr_waterfall_setup_test
    tests/kiwi_sdr_waterfall_setup_test.cpp
)
target_include_directories(kiwi_sdr_waterfall_setup_test PRIVATE src)
target_link_libraries(kiwi_sdr_waterfall_setup_test PRIVATE aethercore Qt6::Core)
add_test(NAME kiwi_sdr_waterfall_setup_test COMMAND kiwi_sdr_waterfall_setup_test)

# Socket-free regression: KiwiSDR zoom_cap (request ceiling) must not replace
# zoom_max (start fixed-point scale); v1.900 shared waterfalls send both.
add_executable(kiwi_sdr_waterfall_zoom_cap_test
    tests/kiwi_sdr_waterfall_zoom_cap_test.cpp
)
target_include_directories(kiwi_sdr_waterfall_zoom_cap_test PRIVATE src)
target_link_libraries(kiwi_sdr_waterfall_zoom_cap_test PRIVATE aethercore Qt6::Core)
add_test(NAME kiwi_sdr_waterfall_zoom_cap_test COMMAND kiwi_sdr_waterfall_zoom_cap_test)

add_executable(kiwi_sdr_trace_math_test
    tests/kiwi_sdr_trace_math_test.cpp
)
target_include_directories(kiwi_sdr_trace_math_test PRIVATE src)
target_link_libraries(kiwi_sdr_trace_math_test PRIVATE Qt6::Core)
add_test(NAME kiwi_sdr_trace_math_test COMMAND kiwi_sdr_trace_math_test)

add_executable(dss_renderer_test
    tests/dss_renderer_test.cpp
    src/gui/DssRenderer.cpp
)
target_include_directories(dss_renderer_test PRIVATE src)
target_link_libraries(dss_renderer_test PRIVATE Qt6::Core Qt6::Gui)
add_test(NAME dss_renderer_test COMMAND dss_renderer_test)

# Socket-free full-width to GPU half-width contract (RFC #5561).
add_executable(fft_line_width_test tests/fft_line_width_test.cpp)
target_include_directories(fft_line_width_test PRIVATE src)
add_test(NAME fft_line_width_test COMMAND fft_line_width_test)

# FFT Smooth: linear-power, edge-clamped, off is bit-identical.
add_executable(fft_trace_smoothing_test tests/fft_trace_smoothing_test.cpp)
target_include_directories(fft_trace_smoothing_test PRIVATE src)
add_test(NAME fft_trace_smoothing_test COMMAND fft_trace_smoothing_test)

# FFT De-comb (cepstral true envelope) on a
# synthetic 105/180 Hz voice comb: comb filled, outline and noise floor kept.
add_executable(fft_trace_decomb_test tests/fft_trace_decomb_test.cpp)
target_include_directories(fft_trace_decomb_test PRIVATE src ${FFTW3_INCLUDE_DIRS})
target_link_libraries(fft_trace_decomb_test PRIVATE aethercore Qt6::Core ${FFTW3_LIBRARIES})
add_test(NAME fft_trace_decomb_test COMMAND fft_trace_decomb_test)

# Transient menu/dialog ownership under nested event-loop teardown (#5566).
# Socket-free; also runs in the unfiltered full-suite and sanitizer lanes.
add_executable(scoped_child_widget_test tests/scoped_child_widget_test.cpp)
target_include_directories(scoped_child_widget_test PRIVATE src)
target_link_libraries(scoped_child_widget_test PRIVATE Qt6::Widgets)
add_test(NAME scoped_child_widget_test COMMAND scoped_child_widget_test)
set_tests_properties(scoped_child_widget_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Socket-free serial selector refresh; injected port lists, real Qt widgets.
add_executable(serial_port_combo_test tests/serial_port_combo_test.cpp)
target_include_directories(serial_port_combo_test PRIVATE src)
target_link_libraries(serial_port_combo_test PRIVATE Qt6::Widgets)
add_test(NAME serial_port_combo_test COMMAND serial_port_combo_test)
set_tests_properties(serial_port_combo_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Serial PTT/CW open-failure classification and advice (#6972), and the wording
# of a device lost while open (#7581): pure logic with an injected device
# probe, so the permission case runs under root CI.
add_executable(serial_open_error_test
    tests/serial_open_error_test.cpp
    src/core/SerialOpenError.cpp
)
target_include_directories(serial_open_error_test PRIVATE src)
target_link_libraries(serial_open_error_test PRIVATE Qt6::Core)
add_test(NAME serial_open_error_test COMMAND serial_open_error_test)

# Serial PTT/CW controller state and session intent (#6972). A missing path
# in a private temporary directory exercises a failed open. On Linux a kernel
# pseudo-terminal, hung up by closing its master, stands in for an unplugged
# adapter (#7581); no socket, peer process or serial hardware.
if(TARGET Qt6::SerialPort)
    add_executable(serial_open_state_test tests/serial_open_state_test.cpp)
    target_include_directories(serial_open_state_test PRIVATE src tests)
    target_link_libraries(serial_open_state_test PRIVATE aethercore Qt6::Core Qt6::SerialPort)
    add_test(NAME serial_open_state_test COMMAND serial_open_state_test)
endif()

if(TARGET Qt6::SerialPort AND UNIX)
    add_library(serial_line_fake SHARED tests/serial_line_fake.cpp)
    target_link_libraries(serial_line_fake PRIVATE ${CMAKE_DL_LIBS})
    add_executable(serial_output_line_test tests/serial_output_line_test.cpp)
    target_include_directories(serial_output_line_test PRIVATE src tests)
    target_link_libraries(serial_output_line_test PRIVATE
        serial_line_fake aethercore Qt6::Core Qt6::SerialPort)
    add_test(NAME serial_output_line_test COMMAND serial_output_line_test)
    set_tests_properties(serial_output_line_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
endif()

add_executable(spectrum_preview_logic_test
    tests/spectrum_preview_logic_test.cpp
)
target_include_directories(spectrum_preview_logic_test PRIVATE src)
target_link_libraries(spectrum_preview_logic_test PRIVATE Qt6::Core)
add_test(NAME spectrum_preview_logic_test COMMAND spectrum_preview_logic_test)

# Waterfall NB Blank impulse test on tile and absolute dB rows (#277):
# header-only pure logic, no Qt. AETHER_SOURCE_DIR because the last block reads
# SpectrumWidget.cpp and .h as text: the widget links into no test, so that
# block pins how the call is written.
add_executable(waterfall_impulse_blanker_test
    tests/waterfall_impulse_blanker_test.cpp
)
target_include_directories(waterfall_impulse_blanker_test PRIVATE src)
target_compile_definitions(waterfall_impulse_blanker_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME waterfall_impulse_blanker_test
    COMMAND waterfall_impulse_blanker_test)

add_executable(rf_gain_presentation_test
    tests/rf_gain_presentation_test.cpp
)
target_include_directories(rf_gain_presentation_test PRIVATE src)
target_link_libraries(rf_gain_presentation_test PRIVATE Qt6::Core)
target_compile_definitions(rf_gain_presentation_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME rf_gain_presentation_test COMMAND rf_gain_presentation_test)

# ANAN droop-correction apply math -- pure C++, no Qt dependency at all.
# Table SELECTION/storage now lives in AnanRxDsp (a runtime map, populated
# live by AnanDroopCalibrator or a per-radio settings load), not a compiled
# lookup, so this only covers applyDroopCorrectionDb()/kDroopCorrectionZero.
add_executable(anan_droop_correction_test
    tests/anan_droop_correction_test.cpp
    src/core/backends/anan/AnanDroopCorrection.cpp
)
target_include_directories(anan_droop_correction_test PRIVATE src)
add_test(NAME anan_droop_correction_test COMMAND anan_droop_correction_test)

add_executable(anan_droop_defaults_test
    tests/anan_droop_defaults_test.cpp
    src/core/backends/anan/AnanDroopDefaults.cpp
    src/core/backends/anan/AnanDroopCorrection.cpp
)
target_include_directories(anan_droop_defaults_test PRIVATE src)
add_test(NAME anan_droop_defaults_test COMMAND anan_droop_defaults_test)

# What the shipped droop defaults do to the NOISE-FLOOR AUTO-ADJUST -- a
# different consumer from the panadapter trace, and the one #5726 opened for
# this radio. Drives the real applyDroopCorrectionDb/applyEdgeFade and the real
# estimateNoiseFloorDbm (NoiseFloorEstimator.h, header-only and Qt-free for
# exactly this reason), so it cannot drift from what the widget runs.
# No socket, no Qt, no radio.
add_executable(anan_droop_noise_floor_test
    tests/anan_droop_noise_floor_test.cpp
    src/core/backends/anan/AnanDroopDefaults.cpp
    src/core/backends/anan/AnanDroopCorrection.cpp
)
target_include_directories(anan_droop_noise_floor_test PRIVATE src)
add_test(NAME anan_droop_noise_floor_test COMMAND anan_droop_noise_floor_test)

# AnanDroopCalibrator's pure math (median-in-power averaging, central-window
# reference, clamp) -- no live radio needed. Ported from this feature's
# original offline prototype (formerly tools/test_anan_droop_calibration.py,
# since superseded by this in-app engine). Links aethercore (matches
# anan_rxdsp_handedness_test's own pattern) rather than compiling
# AnanDroopCalibrator.cpp/AnanDroopCorrection.cpp a second time -- both
# already live in libaethercore.a, and re-compiling AnanDroopCalibrator.cpp
# here too duplicates its moc-generated QObject symbols (multiple
# definition at link time).
add_executable(anan_droop_calibrator_test
    tests/anan_droop_calibrator_test.cpp
)
target_include_directories(anan_droop_calibrator_test PRIVATE src)
target_link_libraries(anan_droop_calibrator_test PRIVATE aethercore Qt6::Core)
add_test(NAME anan_droop_calibrator_test COMMAND anan_droop_calibrator_test)

# Floating-panadapter crash-loop guard (#4617) — pins that a session which died
# inside floatPanadapter() comes up docked instead of replaying the crash.
add_executable(floating_restore_policy_test
    tests/floating_restore_policy_test.cpp
)
target_include_directories(floating_restore_policy_test PRIVATE src)
add_test(NAME floating_restore_policy_test COMMAND floating_restore_policy_test)

# Its file and lock layer (#4901): live vs abandoned pop-out markers, judged by
# the OS lock rather than the PID in the lock file. Files only, under a
# QTemporaryDir; no sockets.
add_executable(floating_restore_markers_test
    tests/floating_restore_markers_test.cpp
    src/gui/FloatingRestoreMarkers.cpp
)
target_include_directories(floating_restore_markers_test PRIVATE src)
target_link_libraries(floating_restore_markers_test PRIVATE Qt6::Core)
add_test(NAME floating_restore_markers_test COMMAND floating_restore_markers_test)

add_executable(software_opengl_request_test
    tests/software_opengl_request_test.cpp
)
target_include_directories(software_opengl_request_test PRIVATE src)
target_link_libraries(software_opengl_request_test PRIVATE Qt6::Core)
add_test(NAME software_opengl_request_test COMMAND software_opengl_request_test)

# Kiwi-display recenter write policy — pins that tune-driven recenters on a
# kiwi-display pan stay widget-local (never pairing a new center with the
# frozen PanadapterModel bandwidth, which snapped the zoom back to the
# kiwi-assignment span).
add_executable(pan_recenter_policy_test
    tests/pan_recenter_policy_test.cpp
)
target_include_directories(pan_recenter_policy_test PRIVATE src)
add_test(NAME pan_recenter_policy_test COMMAND pan_recenter_policy_test)

# Lock view — pins that a locked pan holds its visible range for every tune
# except an explicit jump off-screen, and that a slice drag stops at the edge.
add_executable(pan_view_lock_policy_test
    tests/pan_view_lock_policy_test.cpp
)
target_include_directories(pan_view_lock_policy_test PRIVATE src)
add_test(NAME pan_view_lock_policy_test COMMAND pan_view_lock_policy_test)

# Lock view's MainWindow call sites, as source contracts: no default-graph
# test constructs MainWindow. The widget's gestures are run by the opt-in
# pan_view_lock_widget_test, the decisions by pan_view_lock_policy_test.
add_executable(pan_view_lock_wiring_test tests/pan_view_lock_wiring_test.cpp)
target_link_libraries(pan_view_lock_wiring_test PRIVATE Qt6::Core)
target_compile_definitions(pan_view_lock_wiring_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME pan_view_lock_wiring_test COMMAND pan_view_lock_wiring_test)

# Lock view persistence blob — pure JSON parse/serialize, no AppSettings.
add_executable(view_lock_settings_test tests/view_lock_settings_test.cpp)
target_include_directories(view_lock_settings_test PRIVATE src)
target_link_libraries(view_lock_settings_test PRIVATE Qt6::Core)
add_test(NAME view_lock_settings_test COMMAND view_lock_settings_test)

# A smaller pan layout counts only the closes the model accepted, stops at the
# first refusal, and reflows, saves and reports the layout for the pans that
# exist (#7585). Pure policy header plus a source pin on MainWindow; no radio.
add_executable(pan_layout_shrink_policy_test tests/pan_layout_shrink_policy_test.cpp)
target_include_directories(pan_layout_shrink_policy_test PRIVATE src)
target_link_libraries(pan_layout_shrink_policy_test PRIVATE Qt6::Core)
target_compile_definitions(pan_layout_shrink_policy_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME pan_layout_shrink_policy_test COMMAND pan_layout_shrink_policy_test)

# An operator pan close forgets the pan's Center Lock and its saved intent only
# once the model accepts the close (#7584). Pure helper header; no radio.
add_executable(pan_close_center_lock_test tests/pan_close_center_lock_test.cpp)
target_include_directories(pan_close_center_lock_test PRIVATE src)
target_link_libraries(pan_close_center_lock_test PRIVATE Qt6::Core)
add_test(NAME pan_close_center_lock_test COMMAND pan_close_center_lock_test)

add_executable(waterfall_time_marker_settings_test tests/waterfall_time_marker_settings_test.cpp)
target_include_directories(waterfall_time_marker_settings_test PRIVATE src)
target_link_libraries(waterfall_time_marker_settings_test PRIVATE aethercore Qt6::Core)
add_test(NAME waterfall_time_marker_settings_test COMMAND waterfall_time_marker_settings_test)

# Updates settings document (RFC #5304): defaults, daily throttle, skip
# matching, the known update restored across a restart, stored shape.
# No network.
add_executable(update_settings_test tests/update_settings_test.cpp)
target_include_directories(update_settings_test PRIVATE src)
target_link_libraries(update_settings_test PRIVATE aethercore Qt6::Core)
add_test(NAME update_settings_test COMMAND update_settings_test)

# UpdateChecker's request lifecycle over an in-memory QNetworkAccessManager
# (createRequest override, no sockets): which failures start the daily wait,
# the trigger a result reports, parsed digits only.
add_executable(update_checker_test tests/update_checker_test.cpp)
target_include_directories(update_checker_test PRIVATE src)
target_link_libraries(update_checker_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME update_checker_test COMMAND update_checker_test)

# UpdateChecker's release reading: the real v26.10.3 release JSON into the
# Updates window's tagline and chapters; the installer picked per platform;
# the download-URL allowlist. Pure, no network.
# UpdateInstaller (RFC #5304 Phase 3): the app's side of AetherSDRUpdater:
# its command line, the swap result read once, the rollback memory, the
# self-test marker. No processes started.
add_executable(update_installer_test tests/update_installer_test.cpp)
target_include_directories(update_installer_test PRIVATE src tests)
target_link_libraries(update_installer_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(update_installer_test PROPERTIES AUTOMOC ON)
add_test(NAME update_installer_test COMMAND update_installer_test)

# LinuxInstall (RFC #5304 Phase 5): what --install makes (the release copied,
# current, the menu entry, icon and command), the switch to a staged release
# with its self-test and cleanup, and the relaunch after exit. Temporary
# folders only. Skips on Windows.
add_executable(linux_install_test tests/linux_install_test.cpp)
target_include_directories(linux_install_test PRIVATE src tests)
target_link_libraries(linux_install_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(linux_install_test PROPERTIES AUTOMOC ON)
add_test(NAME linux_install_test COMMAND linux_install_test)

# AppRun's bundled C++ runtime entry kept from programs the app starts, given
# back to its own (BundledRuntime). Starts env(1) twice; no sockets.
add_executable(bundled_runtime_test tests/bundled_runtime_test.cpp)
target_include_directories(bundled_runtime_test PRIVATE src tests)
target_link_libraries(bundled_runtime_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(bundled_runtime_test PROPERTIES AUTOMOC ON)
add_test(NAME bundled_runtime_test COMMAND bundled_runtime_test)

# MacInstall (RFC #5304 Phase 4): the bundle of the binary, the checks before
# the swap (injected), the swap of the staged bundle for the installed one
# with the previous version kept, and UpdateInstaller's prepareSwap and
# finishSwapOnExit. The swap is renamex_np on macOS and renameat2 on Linux, so
# it runs on both; Windows skips it. Temporary folders only.
add_executable(mac_install_test tests/mac_install_test.cpp)
target_include_directories(mac_install_test PRIVATE src tests)
target_link_libraries(mac_install_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(mac_install_test PROPERTIES AUTOMOC ON)
add_test(NAME mac_install_test COMMAND mac_install_test)

# AetherSDRUpdater's folder swap (RFC #5304 Phase 3): UpdateSwap's state
# machine on a simulated clock with injected processes and rename failures,
# on every platform; the Win32 entry point is a thin shell over it. No Qt.
add_executable(update_swap_test tests/update_swap_test.cpp src/updater/UpdateSwap.cpp)
target_include_directories(update_swap_test PRIVATE src)
set_target_properties(update_swap_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME update_swap_test COMMAND update_swap_test)

# UpdateStager (RFC #5304 Phase 2): the signed manifest's checks, choice,
# and a patch bundle built by tools/build_update_manifest.py applied into a
# staging copy of a fixture install, with every negative case of
# docs/architecture/update-manifest.md. file:// downloads, no sockets.
add_executable(update_stager_test tests/update_stager_test.cpp)
target_include_directories(update_stager_test PRIVATE src tests)
target_link_libraries(update_stager_test PRIVATE aethercore aether_monocypher Qt6::Core Qt6::Network Qt6::Test)
target_compile_definitions(update_stager_test PRIVATE
    UPDATE_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/update"
    UPDATE_SIGNING_PUB="${CMAKE_SOURCE_DIR}/packaging/update-signing.pub")
set_target_properties(update_stager_test PROPERTIES AUTOMOC ON)
add_test(NAME update_stager_test COMMAND update_stager_test)

# UpdateController (RFC #5304 Phase 3): Install update, Cancel, what stays
# staged across launches, Skip, Restart to update and the install on quit,
# against the same fixture with file:// downloads and a fake helper.
add_executable(update_controller_test tests/update_controller_test.cpp)
target_include_directories(update_controller_test PRIVATE src tests)
target_link_libraries(update_controller_test PRIVATE aethercore aether_monocypher Qt6::Core Qt6::Network Qt6::Test)
target_compile_definitions(update_controller_test PRIVATE
    UPDATE_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/update")
set_target_properties(update_controller_test PROPERTIES AUTOMOC ON)
add_test(NAME update_controller_test COMMAND update_controller_test)

add_executable(update_release_notes_test tests/update_release_notes_test.cpp)
target_include_directories(update_release_notes_test PRIVATE src)
target_link_libraries(update_release_notes_test PRIVATE aethercore Qt6::Core Qt6::Network)
target_compile_definitions(update_release_notes_test PRIVATE
    UPDATE_RELEASE_FIXTURE="${CMAKE_SOURCE_DIR}/tests/fixtures/release/v26.10.3.json")
add_test(NAME update_release_notes_test COMMAND update_release_notes_test)

# The Updates window over the in-memory transport and the real v26.10.3
# release JSON: each view, plain-text release text, Skip, the mirrored
# toggle, and Install update in place over tests/fixtures/update with
# file:// downloads and a fake helper. No sockets.
add_executable(updates_window_test
    tests/updates_window_test.cpp
    src/gui/UpdatesWindow.cpp
    src/gui/FirmwareUpdateCard.cpp
    src/gui/CanonPrompt.cpp
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_canon_window>
)
target_include_directories(updates_window_test PRIVATE src tests)
target_link_libraries(updates_window_test PRIVATE
    aetherdesktop_support aethercore aether_monocypher Qt6::Core Qt6::Widgets Qt6::Network Qt6::Test)
target_compile_definitions(updates_window_test PRIVATE
    UPDATE_RELEASE_FIXTURE="${CMAKE_SOURCE_DIR}/tests/fixtures/release/v26.10.3.json"
    UPDATE_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/update")
set_target_properties(updates_window_test PROPERTIES AUTOMOC ON)
add_test(NAME updates_window_test COMMAND updates_window_test)

add_executable(extended_tnf_settings_test tests/extended_tnf_settings_test.cpp)
target_include_directories(extended_tnf_settings_test PRIVATE src)
target_link_libraries(extended_tnf_settings_test PRIVATE aethercore Qt6::Core)
add_test(NAME extended_tnf_settings_test COMMAND extended_tnf_settings_test)

# Pure row/timestamp geometry, no sockets or radio peer.
add_executable(waterfall_time_markers_test tests/waterfall_time_markers_test.cpp)
target_include_directories(waterfall_time_markers_test PRIVATE src)
target_link_libraries(waterfall_time_markers_test PRIVATE Qt6::Core)
add_test(NAME waterfall_time_markers_test COMMAND waterfall_time_markers_test)

# Waterfall time scale ms-per-row: the lock against row jitter (#106) and the
# conditions under which it is replaced. Header-only pure logic, no Qt.
add_executable(waterfall_time_scale_lock_test tests/waterfall_time_scale_lock_test.cpp)
target_include_directories(waterfall_time_scale_lock_test PRIVATE src)
add_test(NAME waterfall_time_scale_lock_test COMMAND waterfall_time_scale_lock_test)

add_executable(waterfall_history_buffer_test
    tests/waterfall_history_buffer_test.cpp
    src/gui/WaterfallHistoryBuffer.cpp
)
target_include_directories(waterfall_history_buffer_test PRIVATE src)
target_link_libraries(waterfall_history_buffer_test PRIVATE Qt6::Core)
add_test(NAME waterfall_history_buffer_test COMMAND waterfall_history_buffer_test)

add_executable(waterfall_pan_filter_test tests/waterfall_pan_filter_test.cpp)
target_include_directories(waterfall_pan_filter_test PRIVATE src)
target_link_libraries(waterfall_pan_filter_test PRIVATE Qt6::Core)
add_test(NAME waterfall_pan_filter_test COMMAND waterfall_pan_filter_test)

# 16-bit waterfall rows (#8077): encoding, and level parity with the 8-bit law.
add_executable(waterfall_value_test tests/waterfall_value_test.cpp)
target_include_directories(waterfall_value_test PRIVATE src)
target_compile_definitions(waterfall_value_test PRIVATE
    WATERFALL_VALUE_SHADER_PATH="${CMAKE_SOURCE_DIR}/resources/shaders/texturedquad_rowvalues.frag")
target_link_libraries(waterfall_value_test PRIVATE Qt6::Core Qt6::Gui)
add_test(NAME waterfall_value_test COMMAND waterfall_value_test)

# Scrollback length to kept rows, ring chunk occupancy, settings document.
add_executable(waterfall_scrollback_test tests/waterfall_scrollback_test.cpp)
target_include_directories(waterfall_scrollback_test PRIVATE src)
target_link_libraries(waterfall_scrollback_test PRIVATE Qt6::Core)
add_test(NAME waterfall_scrollback_test COMMAND waterfall_scrollback_test)

add_executable(kiwi_sdr_redirect_policy_test
    tests/kiwi_sdr_redirect_policy_test.cpp
    src/core/KiwiSdrRedirectPolicy.cpp
)
target_include_directories(kiwi_sdr_redirect_policy_test PRIVATE src)
target_link_libraries(kiwi_sdr_redirect_policy_test PRIVATE Qt6::Core)
add_test(NAME kiwi_sdr_redirect_policy_test COMMAND kiwi_sdr_redirect_policy_test)

add_executable(receive_presentation_sync_test
    tests/receive_presentation_sync_test.cpp
    src/core/ReceivePresentationSync.cpp
)
target_include_directories(receive_presentation_sync_test PRIVATE src)
target_link_libraries(receive_presentation_sync_test PRIVATE Qt6::Core)
add_test(NAME receive_presentation_sync_test COMMAND receive_presentation_sync_test)

# Directory-mirror JSON parser + external-API (ext_api) policy honoring.
add_executable(kiwi_public_directory_test
    tests/kiwi_public_directory_test.cpp
    src/core/KiwiPublicDirectory.cpp
    src/core/NetworkDiagnostics.cpp
)
target_include_directories(kiwi_public_directory_test PRIVATE src)
target_link_libraries(kiwi_public_directory_test PRIVATE Qt6::Core Qt6::Network)
target_compile_definitions(kiwi_public_directory_test PRIVATE AETHERSDR_VERSION="${PROJECT_VERSION}")
set_target_properties(kiwi_public_directory_test PROPERTIES AUTOMOC ON)
add_test(NAME kiwi_public_directory_test COMMAND kiwi_public_directory_test)

# Demonstration tool: honest, API-policy-aware read of the AetherSDR mirror
# (proof-of-concept shown to operators — see docs/kiwisdr-public-directory.md).
# not registered: directory demonstration tool that contacts the public mirror.
add_executable(kiwi_directory_poc
    tools/kiwi_directory_poc.cpp
    src/core/KiwiPublicDirectory.cpp
    src/core/NetworkDiagnostics.cpp
)
target_include_directories(kiwi_directory_poc PRIVATE src)
target_link_libraries(kiwi_directory_poc PRIVATE Qt6::Core Qt6::Network)
target_compile_definitions(kiwi_directory_poc PRIVATE AETHERSDR_VERSION="${PROJECT_VERSION}")
set_target_properties(kiwi_directory_poc PROPERTIES AUTOMOC ON)

add_executable(client_gate_test
    tests/client_gate_test.cpp
    src/core/ClientGate.cpp
)
target_include_directories(client_gate_test PRIVATE src)
add_test(NAME client_gate_test COMMAND client_gate_test)

add_executable(client_tube_test
    tests/client_tube_test.cpp
    src/core/ClientTube.cpp
)
target_include_directories(client_tube_test PRIVATE src)
add_test(NAME client_tube_test COMMAND client_tube_test)

add_executable(client_pudu_test
    tests/client_pudu_test.cpp
    src/core/ClientPudu.cpp
)
target_include_directories(client_pudu_test PRIVATE src)
add_test(NAME client_pudu_test COMMAND client_pudu_test)

# ClientClarity against the offline prototype (tests/fixtures/clarity, written
# by tools/clarity_weights.py), and its streaming, ceiling and file guards.
add_executable(tx_clarity_test tests/tx_clarity_test.cpp)
target_compile_definitions(tx_clarity_test PRIVATE
    CLARITY_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/clarity")
target_include_directories(tx_clarity_test PRIVATE src tests)
target_link_libraries(tx_clarity_test PRIVATE aethercore Qt6::Core)
add_test(NAME tx_clarity_test COMMAND tx_clarity_test)
# ClientCfc, the AetherTX stage around WDSP's CFC (RFC #4836): unity, delay
# equal to the reported latency, per-band gain, post-EQ, range limits, and an
# FFT-size change with no gap and no leaked block. Socket-free.
add_executable(client_cfc_test tests/client_cfc_test.cpp)
target_include_directories(client_cfc_test PRIVATE src)
target_link_libraries(client_cfc_test PRIVATE aethercore Qt6::Core)
add_test(NAME client_cfc_test COMMAND client_cfc_test)

# ClientMultiband, the AetherTX four-band compressor (RFC #4836): flat sum, no
# delay, curves, Amount, range limits, solo off the air, live view. Socket-free.
add_executable(client_multiband_test tests/client_multiband_test.cpp)
target_include_directories(client_multiband_test PRIVATE src)
target_link_libraries(client_multiband_test PRIVATE aethercore Qt6::Core)
add_test(NAME client_multiband_test COMMAND client_multiband_test)

# Runs a WAV through AetherTX's Multiband and CFC (see the file's header).
# not registered: offline tool that needs a user-supplied recording.
add_executable(tx_tone_replay EXCLUDE_FROM_ALL tools/tx_tone_replay.cpp)
target_include_directories(tx_tone_replay PRIVATE src)
target_link_libraries(tx_tone_replay PRIVATE aethercore Qt6::Core)

# AetherSDR WDSP patch 28: the standalone RFC #4836 CFC's gain
# reduction against a real TXA channel given the same settings and audio,
# and no WDSP allocation when settings are applied on the audio thread.
add_executable(wdsp_patch_parity_test tests/wdsp_patch_parity_test.cpp)
target_include_directories(wdsp_patch_parity_test PRIVATE src)
target_link_libraries(wdsp_patch_parity_test PRIVATE aethercore Qt6::Core)
add_test(NAME wdsp_patch_parity_test COMMAND wdsp_patch_parity_test)

add_executable(client_reverb_test
    tests/client_reverb_test.cpp
    src/core/ClientReverb.cpp
)
target_include_directories(client_reverb_test PRIVATE src)
add_test(NAME client_reverb_test COMMAND client_reverb_test)

add_executable(iambic_keyer_test
    tests/iambic_keyer_test.cpp
    src/core/IambicKeyer.cpp
    $<TARGET_OBJECTS:aether_test_tx_coordinator>
    src/core/ThreadName.cpp
)
target_include_directories(iambic_keyer_test PRIVATE src)
target_link_libraries(iambic_keyer_test PRIVATE Qt6::Core)
if(UNIX)
    target_link_libraries(iambic_keyer_test PRIVATE pthread)
endif()
add_test(NAME iambic_keyer_test COMMAND iambic_keyer_test)

add_executable(passive_spots_policy_test
    tests/passive_spots_policy_test.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    src/core/SpotCommandPolicy.cpp
)
target_include_directories(passive_spots_policy_test PRIVATE src)
target_compile_definitions(passive_spots_policy_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(passive_spots_policy_test PRIVATE Qt6::Core)
add_test(NAME passive_spots_policy_test COMMAND passive_spots_policy_test)

# MainWindow raises the unsupported-control notice when a TGXL reached by IP
# refuses OPERATE / STANDBY / BYPASS. Source pin: MainWindow has no test seam.
add_executable(tgxl_refused_notice_wiring_test tests/tgxl_refused_notice_wiring_test.cpp)
target_compile_definitions(tgxl_refused_notice_wiring_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(tgxl_refused_notice_wiring_test PRIVATE Qt6::Core)
add_test(NAME tgxl_refused_notice_wiring_test COMMAND tgxl_refused_notice_wiring_test)

# Right-click on a client-side spot label offers Remove Spot and removes it
# locally, never as `spot remove` wire text (#6037). Header-only helpers;
# offscreen QMenu, socket-free.
add_executable(spot_label_menu_test tests/spot_label_menu_test.cpp)
target_include_directories(spot_label_menu_test PRIVATE src)
target_compile_definitions(spot_label_menu_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(spot_label_menu_test PRIVATE Qt6::Core Qt6::Widgets)
add_test(NAME spot_label_menu_test COMMAND spot_label_menu_test)
set_tests_properties(spot_label_menu_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(spot_mode_resolver_test
    tests/spot_mode_resolver_test.cpp
    src/core/SpotModeResolver.cpp
)
target_include_directories(spot_mode_resolver_test PRIVATE src)
target_link_libraries(spot_mode_resolver_test PRIVATE Qt6::Core)
add_test(NAME spot_mode_resolver_test COMMAND spot_mode_resolver_test)

# SpotHub's newest-spot-follows-the-viewport decision (#4889), header-only
# and dependency-free by design so it's testable without DxClusterDialog's
# full client/model dependency graph.
add_executable(spot_auto_scroll_test
    tests/spot_auto_scroll_test.cpp
)
target_include_directories(spot_auto_scroll_test PRIVATE src)
target_link_libraries(spot_auto_scroll_test PRIVATE Qt6::Core)
add_test(NAME spot_auto_scroll_test COMMAND spot_auto_scroll_test)

# SpotHub WSJT-X feed: per-instance dial frequency for Decode placement
# (#3595). Header-only and Qt-Core-only so it runs without WsjtxClient's
# QUdpSocket / LogManager dependency graph. Socket-free by design — the UDP
# framing is unchanged by the fix.
add_executable(wsjtx_dial_tracker_test
    tests/wsjtx_dial_tracker_test.cpp
)
target_include_directories(wsjtx_dial_tracker_test PRIVATE src)
target_link_libraries(wsjtx_dial_tracker_test PRIVATE Qt6::Core)
add_test(NAME wsjtx_dial_tracker_test COMMAND wsjtx_dial_tracker_test)

# SpotHub WSJT-X feed: Rx/Tx frequency overlay (#4526). Header-only and
# Qt-Core-only, same lane as wsjtx_dial_tracker_test above — pins the dial+
# offset resolution and the refuse-rather-than-guess fallback when Status's
# later fields could not be read, AND (RFC #4526 review item 1) the actual
# QDataStream byte parsing in parseWsjtxStatusBody() — field order/framing
# for DX Call/Report/Tx Mode/Tx Enabled/Transmitting/Decoding/[Rx DF/Tx DF] —
# via hand-built buffers using the same wsjtxReadQString/wsjtxReadBool
# primitives WsjtxClient.cpp itself calls (WsjtxWireHelpers.h). Still does
# NOT link WsjtxClient.cpp/LogManager/AppSettings — parseWsjtxStatusBody()
# is exercised directly, header-only, same as the rest of this target.
add_executable(wsjtx_status_freq_test
    tests/wsjtx_status_freq_test.cpp
)
target_include_directories(wsjtx_status_freq_test PRIVATE src)
target_link_libraries(wsjtx_status_freq_test PRIVATE Qt6::Core)
add_test(NAME wsjtx_status_freq_test COMMAND wsjtx_status_freq_test)

add_executable(n1mm_spot_client_test
    tests/n1mm_spot_client_test.cpp
    src/core/N1MMSpotParser.cpp
    src/models/BandSettings.cpp
)
target_include_directories(n1mm_spot_client_test PRIVATE src)
target_link_libraries(n1mm_spot_client_test PRIVATE Qt6::Core)
add_test(NAME n1mm_spot_client_test COMMAND n1mm_spot_client_test)

# DX-cluster "DX de" line parsing: DXSpider/AR-Cluster/CC Cluster/RBN must
# parse as before; GoCluster's fixed tail splits off only behind its banner gate.
add_executable(dx_spot_line_parser_test
    tests/dx_spot_line_parser_test.cpp
    src/core/DxSpotLineParser.cpp
)
target_include_directories(dx_spot_line_parser_test PRIVATE src)
target_link_libraries(dx_spot_line_parser_test PRIVATE Qt6::Core)
add_test(NAME dx_spot_line_parser_test COMMAND dx_spot_line_parser_test)

add_executable(eibi_client_test
    tests/eibi_client_test.cpp
)
target_include_directories(eibi_client_test PRIVATE src)
target_link_libraries(eibi_client_test PRIVATE Qt6::Core Qt6::Network Qt6::Test aethercore)
add_test(NAME eibi_client_test COMMAND eibi_client_test)

# Binds ephemeral loopback TCP and WebSocket listeners for the feed tests.
# A failed listen returns immediately through QVERIFY.
add_executable(spot_feed_silence_test
    tests/spot_feed_silence_test.cpp
)
target_include_directories(spot_feed_silence_test PRIVATE src)
target_link_libraries(spot_feed_silence_test PRIVATE
    Qt6::Core Qt6::Network Qt6::Test aethercore)
set_target_properties(spot_feed_silence_test PROPERTIES AUTOMOC ON)
add_test(NAME spot_feed_silence_test COMMAND spot_feed_silence_test)
set_tests_properties(spot_feed_silence_test PROPERTIES TIMEOUT 60)

add_executable(navtex_model_test
    tests/navtex_model_test.cpp
    src/models/NavtexModel.cpp
    src/core/backends/flex/FlexTransmitServiceStatus.cpp
)
target_include_directories(navtex_model_test PRIVATE src tests)
target_link_libraries(navtex_model_test PRIVATE Qt6::Core Qt6::Test)
add_test(NAME navtex_model_test COMMAND navtex_model_test)

add_executable(flex_waveform_model_test
    tests/flex_waveform_model_test.cpp
    src/models/FlexWaveformModel.cpp
)
target_include_directories(flex_waveform_model_test PRIVATE src)
target_link_libraries(flex_waveform_model_test PRIVATE Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME flex_waveform_model_test COMMAND flex_waveform_model_test)

# Docker-waveform install gate policy (#4210) — header-only, pure logic.
add_executable(waveform_install_gate_test
    tests/waveform_install_gate_test.cpp
)
target_include_directories(waveform_install_gate_test PRIVATE src)
target_link_libraries(waveform_install_gate_test PRIVATE Qt6::Core)
add_test(NAME waveform_install_gate_test COMMAND waveform_install_gate_test)

# radioStillChosen(): a finished Remote Access download or picked waveform
# file installs only within the control session it was chosen in. A real
# RadioModel with no backend connected; socket-free.
add_executable(waveform_install_session_test tests/waveform_install_session_test.cpp)
target_include_directories(waveform_install_session_test PRIVATE src tests)
target_link_libraries(waveform_install_session_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME waveform_install_session_test COMMAND waveform_install_session_test)
set_tests_properties(waveform_install_session_test PROPERTIES TIMEOUT 30)

# D-STAR capability/build visibility. Pure policy:
# no QApplication, settings, helper process, serial device, or sockets.
add_executable(dstar_availability_gate_test tests/dstar_availability_gate_test.cpp)
target_include_directories(dstar_availability_gate_test PRIVATE src)
add_test(NAME dstar_availability_gate_test COMMAND dstar_availability_gate_test)

# DVK indicator availability — TX-slice mode + the radio's DVK entitlement.
# Header-only, pure logic.
add_executable(dvk_availability_gate_test
    tests/dvk_availability_gate_test.cpp
)
target_include_directories(dvk_availability_gate_test PRIVATE src)
target_link_libraries(dvk_availability_gate_test PRIVATE Qt6::Core)
add_test(NAME dvk_availability_gate_test COMMAND dvk_availability_gate_test)

# SmartSDR+ entitlement: a lapsed subscription keeps the features released
# before it expired. Header-only rules, no radio.
add_executable(license_entitlement_test
    tests/license_entitlement_test.cpp
)
target_include_directories(license_entitlement_test PRIVATE src)
target_link_libraries(license_entitlement_test PRIVATE Qt6::Core)
add_test(NAME license_entitlement_test COMMAND license_entitlement_test)

# Who is holding live RX off the shared sink while audio plays back through it
# (the QSO recorder, the PUDU monitor, a voice keyer preview). Header-only
# policy, no radio and no audio device.
add_executable(rx_playback_mute_owners_test
    tests/rx_playback_mute_owners_test.cpp
)
target_include_directories(rx_playback_mute_owners_test PRIVATE src)
target_link_libraries(rx_playback_mute_owners_test PRIVATE Qt6::Core)
add_test(NAME rx_playback_mute_owners_test COMMAND rx_playback_mute_owners_test)

add_executable(digital_voice_waveform_process_test
    tests/digital_voice_waveform_process_test.cpp
    src/core/BundledRuntime.cpp
    src/core/DigitalVoiceWaveformTelemetry.cpp
    src/core/DigitalVoiceWaveformProcess.cpp
    src/core/DigitalVoiceModeRegistry.cpp
    src/models/DigitalVoiceWaveformHistory.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(digital_voice_waveform_process_test PRIVATE src)
target_link_libraries(digital_voice_waveform_process_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME digital_voice_waveform_process_test COMMAND digital_voice_waveform_process_test)

add_executable(digital_voice_slice_lifecycle_test
    tests/digital_voice_slice_lifecycle_test.cpp
    $<TARGET_OBJECTS:aether_test_slice_model>
    $<TARGET_OBJECTS:aether_test_digital_voice_mode_registry>
)
target_include_directories(digital_voice_slice_lifecycle_test PRIVATE src)
target_link_libraries(digital_voice_slice_lifecycle_test PRIVATE Qt6::Core Qt6::Test)
add_test(NAME digital_voice_slice_lifecycle_test COMMAND digital_voice_slice_lifecycle_test)

add_executable(mode_cycle_test
    tests/mode_cycle_test.cpp
    src/core/DigitalVoiceModeRegistry.cpp
)
target_include_directories(mode_cycle_test PRIVATE src)
target_compile_definitions(mode_cycle_test PRIVATE AETHER_ENABLE_DIGITAL_VOICE_HELPER)
target_link_libraries(mode_cycle_test PRIVATE Qt6::Core)
add_test(NAME mode_cycle_test COMMAND mode_cycle_test)

add_executable(dstar_model_test
    tests/dstar_model_test.cpp
    src/models/DStarModel.cpp
    src/core/BundledRuntime.cpp
    src/core/DigitalVoiceWaveformTelemetry.cpp
    src/core/DigitalVoiceWaveformProcess.cpp
    src/core/DigitalVoiceModeRegistry.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(dstar_model_test PRIVATE src)
target_link_libraries(dstar_model_test PRIVATE Qt6::Core Qt6::Network Qt6::Test)
if(Qt6SerialPort_FOUND)
    target_compile_definitions(dstar_model_test PRIVATE HAVE_SERIALPORT)
    target_link_libraries(dstar_model_test PRIVATE Qt6::SerialPort)
endif()
add_test(NAME dstar_model_test COMMAND dstar_model_test)

add_executable(dstar_accessibility_test
    tests/dstar_accessibility_test.cpp
    src/gui/DStarAccessibility.cpp
)
target_include_directories(dstar_accessibility_test PRIVATE src)
target_link_libraries(dstar_accessibility_test PRIVATE Qt6::Widgets)
add_test(NAME dstar_accessibility_test COMMAND dstar_accessibility_test)
set_tests_properties(dstar_accessibility_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(acom_protocol_test
    tests/acom_protocol_test.cpp
    src/core/AcomProtocol.cpp
)
target_include_directories(acom_protocol_test PRIVATE src)
target_link_libraries(acom_protocol_test PRIVATE Qt6::Core)
add_test(NAME acom_protocol_test COMMAND acom_protocol_test)

# HF Gateway host interface (RFC #7296): pure framing, parsing and
# formatting. No sockets, no settings.
add_executable(modem_host_protocol_test
    tests/modem_host_protocol_test.cpp
    src/core/hfgateway/ModemHostProtocol.cpp
)
target_include_directories(modem_host_protocol_test PRIVATE src)
target_link_libraries(modem_host_protocol_test PRIVATE Qt6::Core)
add_test(NAME modem_host_protocol_test COMMAND modem_host_protocol_test)

# HF Gateway client logic (RFC #7296): positional reply matching and the
# transmit permission, with no sockets.
add_executable(modem_host_session_test
    tests/modem_host_session_test.cpp
    src/core/hfgateway/ModemHostSession.cpp
    src/core/hfgateway/ModemHostProtocol.cpp
)
target_include_directories(modem_host_session_test PRIVATE src)
target_link_libraries(modem_host_session_test PRIVATE Qt6::Core)
add_test(NAME modem_host_session_test COMMAND modem_host_session_test)

# HF Gateway configuration (RFC #7296): the pure JSON round trip and the
# validation of stored documents. No AppSettings.
add_executable(hf_gateway_config_test
    tests/hf_gateway_config_test.cpp
    src/core/hfgateway/HfGatewayConfig.cpp
)
target_include_directories(hf_gateway_config_test PRIVATE src)
target_link_libraries(hf_gateway_config_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME hf_gateway_config_test COMMAND hf_gateway_config_test)

# HF Gateway Stage 1 engine (RFC #7296): the receive-only guarantees, with
# no socket opened.
add_executable(hf_gateway_engine_test tests/hf_gateway_engine_test.cpp)
target_include_directories(hf_gateway_engine_test PRIVATE src)
target_link_libraries(hf_gateway_engine_test PRIVATE aethercore Qt6::Core)
add_test(NAME hf_gateway_engine_test COMMAND hf_gateway_engine_test)

add_executable(lp100a_protocol_test
    tests/lp100a_protocol_test.cpp
    src/core/LpMeterProtocol.cpp
)
target_include_directories(lp100a_protocol_test PRIVATE src)
target_link_libraries(lp100a_protocol_test PRIVATE Qt6::Core)
add_test(NAME lp100a_protocol_test COMMAND lp100a_protocol_test)

# Socket-free diagnostic state and rejected writes through an in-memory device.
# The connection's QTcpSocket stays inert; no peer, listener or serial port opens.
add_executable(lp100a_connection_test tests/lp100a_connection_test.cpp)
target_include_directories(lp100a_connection_test PRIVATE src tests)
target_link_libraries(lp100a_connection_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME lp100a_connection_test COMMAND lp100a_connection_test)
set_tests_properties(lp100a_connection_test PROPERTIES TIMEOUT 15)
# Socket-free connection timing: QBuffer is the only active transport.
add_executable(lp100a_clock_test tests/lp100a_clock_test.cpp)
target_include_directories(lp100a_clock_test PRIVATE src tests)
target_link_libraries(lp100a_clock_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME lp100a_clock_test COMMAND lp100a_clock_test)
set_tests_properties(lp100a_clock_test PROPERTIES TIMEOUT 15)

# LP-500 / LP-700 HID codec against reports captured off an LP-700.
add_executable(lp500_protocol_test
    tests/lp500_protocol_test.cpp
    src/core/Lp500Protocol.cpp
)
target_include_directories(lp500_protocol_test PRIVATE src)
target_link_libraries(lp500_protocol_test PRIVATE Qt6::Core)
add_test(NAME lp500_protocol_test COMMAND lp500_protocol_test)

# LP-500 / LP-700 applet's AVG and PK bars fed synthetic readings (RFC #8068).
# Socket-free: no HID port, no meter, no radio.
add_executable(lp500_meter_applet_test
    tests/lp500_meter_applet_test.cpp
    src/gui/Lp500MeterApplet.cpp
    src/core/Lp500Protocol.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(lp500_meter_applet_test PRIVATE src tests)
target_link_libraries(lp500_meter_applet_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
set_target_properties(lp500_meter_applet_test PROPERTIES AUTOMOC ON)
add_test(NAME lp500_meter_applet_test COMMAND lp500_meter_applet_test)
set_tests_properties(lp500_meter_applet_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# LP-100A and LP-500/700 status-pill text and border contrast across both
# bundled themes (#7955, #7941). Socket-free: no serial, HID or radio.
add_executable(lp_meter_pill_contrast_test
    tests/lp_meter_pill_contrast_test.cpp
    src/gui/LpMeterApplet.cpp
    src/core/LpMeterProtocol.cpp
    src/gui/Lp500MeterApplet.cpp
    src/core/Lp500Protocol.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(lp_meter_pill_contrast_test PRIVATE src tests)
target_link_libraries(lp_meter_pill_contrast_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
set_target_properties(lp_meter_pill_contrast_test PROPERTIES AUTOMOC ON)
add_test(NAME lp_meter_pill_contrast_test COMMAND lp_meter_pill_contrast_test)
set_tests_properties(lp_meter_pill_contrast_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Connection state through an injected HID port; no USB device is opened.
add_executable(lp500_connection_test tests/lp500_connection_test.cpp)
target_include_directories(lp500_connection_test PRIVATE src tests)
target_link_libraries(lp500_connection_test PRIVATE aethercore Qt6::Core)
add_test(NAME lp500_connection_test COMMAND lp500_connection_test)
set_tests_properties(lp500_connection_test PROPERTIES TIMEOUT 15)

add_executable(spe_protocol_test
    tests/spe_protocol_test.cpp
    src/core/SpeProtocol.cpp
)
target_include_directories(spe_protocol_test PRIVATE src)
target_link_libraries(spe_protocol_test PRIVATE Qt6::Core)
add_test(NAME spe_protocol_test COMMAND spe_protocol_test)

add_executable(kxpa100_protocol_test tests/kxpa100_protocol_test.cpp src/core/Kxpa100Protocol.cpp)
target_include_directories(kxpa100_protocol_test PRIVATE src)
target_link_libraries(kxpa100_protocol_test PRIVATE Qt6::Core)
add_test(NAME kxpa100_protocol_test COMMAND kxpa100_protocol_test)

add_executable(kxpa100_maintenance_test tests/kxpa100_maintenance_test.cpp
    src/core/Kxpa100Maintenance.cpp src/core/Kxpa100Protocol.cpp)
target_include_directories(kxpa100_maintenance_test PRIVATE src)
target_link_libraries(kxpa100_maintenance_test PRIVATE Qt6::Core)
target_compile_definitions(kxpa100_maintenance_test PRIVATE
    KXPA100_FIXTURE_PATH="${CMAKE_SOURCE_DIR}/tests/fixtures/kxpa100/synthetic.KXPAConfig"
    KXPA100_INVALID_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/kxpa100")
add_test(NAME kxpa100_maintenance_test COMMAND kxpa100_maintenance_test)

add_executable(kxpa100_model_test tests/kxpa100_model_test.cpp
    src/models/Kxpa100Model.cpp src/models/Kxpa100Model_Maintenance.cpp src/models/Kxpa100Model.h
    src/core/Kxpa100Protocol.cpp src/core/Kxpa100Maintenance.cpp)
target_include_directories(kxpa100_model_test PRIVATE src)
target_link_libraries(kxpa100_model_test PRIVATE Qt6::Core Qt6::Network Qt6::Test)
if(TARGET Qt6::SerialPort)
    target_compile_definitions(kxpa100_model_test PRIVATE HAVE_SERIALPORT)
    target_link_libraries(kxpa100_model_test PRIVATE Qt6::SerialPort)
endif()
add_test(NAME kxpa100_model_test COMMAND kxpa100_model_test)

add_executable(kat500_protocol_test tests/kat500_protocol_test.cpp src/core/Kat500Protocol.cpp)
target_include_directories(kat500_protocol_test PRIVATE src)
target_link_libraries(kat500_protocol_test PRIVATE Qt6::Core)
add_test(NAME kat500_protocol_test COMMAND kat500_protocol_test)

add_executable(kat500_maintenance_test tests/kat500_maintenance_test.cpp
    src/core/Kat500Maintenance.cpp src/core/Kat500Protocol.cpp)
target_include_directories(kat500_maintenance_test PRIVATE src)
target_link_libraries(kat500_maintenance_test PRIVATE Qt6::Core)
target_compile_definitions(kat500_maintenance_test PRIVATE
    KAT500_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/kat500/utility-1.23.11.9.KAT500Config")
add_test(NAME kat500_maintenance_test COMMAND kat500_maintenance_test)

# Injected transport and clock; no serial port or network peer is opened.
add_executable(kat500_model_test tests/kat500_model_test.cpp src/models/Kat500Model.cpp
    src/models/Kat500Model.h src/core/Kat500Protocol.cpp src/core/Kat500Maintenance.cpp)
target_include_directories(kat500_model_test PRIVATE src)
target_link_libraries(kat500_model_test PRIVATE Qt6::Core Qt6::Network Qt6::Test)
target_compile_definitions(kat500_model_test PRIVATE
    KAT500_CONFIGURATION_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/kat500/configuration-readback.json")
if(TARGET Qt6::SerialPort)
    target_compile_definitions(kat500_model_test PRIVATE HAVE_SERIALPORT)
    target_link_libraries(kat500_model_test PRIVATE Qt6::SerialPort)
endif()
add_test(NAME kat500_model_test COMMAND kat500_model_test)

add_executable(kxpa100_applet_test tests/kxpa100_applet_test.cpp
    src/gui/Kxpa100Applet.cpp src/models/Kxpa100Model.cpp src/models/Kxpa100Model_Maintenance.cpp src/models/Kxpa100Model.h
    src/core/Kxpa100Protocol.cpp src/core/Kxpa100Maintenance.cpp
    src/gui/CanonSurface.cpp $<TARGET_OBJECTS:aether_test_canon_window> $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_theme_manager> $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings> $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer> $<TARGET_OBJECTS:aether_test_resources>)
target_include_directories(kxpa100_applet_test PRIVATE src tests)
target_link_libraries(kxpa100_applet_test PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::Widgets Qt6::Test)
add_test(NAME kxpa100_applet_test COMMAND kxpa100_applet_test)
set_tests_properties(kxpa100_applet_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
add_executable(kat500_applet_test tests/kat500_applet_test.cpp
    src/gui/Kat500Applet.cpp src/models/Kat500Model.cpp src/models/Kat500Model.h
    src/core/Kat500Protocol.cpp src/core/Kat500Maintenance.cpp
    src/gui/CanonSurface.cpp $<TARGET_OBJECTS:aether_test_canon_window> $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_theme_manager> $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings> $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer> $<TARGET_OBJECTS:aether_test_resources>)
target_include_directories(kat500_applet_test PRIVATE src tests)
target_link_libraries(kat500_applet_test PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::Widgets Qt6::Test)
add_test(NAME kat500_applet_test COMMAND kat500_applet_test)
set_tests_properties(kat500_applet_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
add_executable(kxpa100_advanced_widget_test tests/kxpa100_advanced_widget_test.cpp
    src/gui/Kxpa100AdvancedWidget.cpp src/models/Kxpa100Model.cpp src/models/Kxpa100Model_Maintenance.cpp src/models/Kxpa100Model.h
    src/core/Kxpa100Protocol.cpp src/core/Kxpa100Maintenance.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager> $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings> $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer> $<TARGET_OBJECTS:aether_test_resources>)
target_include_directories(kxpa100_advanced_widget_test PRIVATE src tests)
target_link_libraries(kxpa100_advanced_widget_test PRIVATE Qt6::Core Qt6::Network Qt6::Widgets Qt6::Test)
add_test(NAME kxpa100_advanced_widget_test COMMAND kxpa100_advanced_widget_test)
set_tests_properties(kxpa100_advanced_widget_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

target_compile_definitions(kxpa100_advanced_widget_test PRIVATE KXPA100_FIXTURE_PATH="${CMAKE_SOURCE_DIR}/tests/fixtures/kxpa100/synthetic.KXPAConfig")
add_executable(kat500_advanced_widget_test tests/kat500_advanced_widget_test.cpp
    src/gui/Kat500AdvancedWidget.cpp src/models/Kat500Model.cpp src/models/Kat500Model.h
    src/core/Kat500Protocol.cpp src/core/Kat500Maintenance.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager> $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings> $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer> $<TARGET_OBJECTS:aether_test_resources>)
target_include_directories(kat500_advanced_widget_test PRIVATE src tests)
target_link_libraries(kat500_advanced_widget_test PRIVATE Qt6::Core Qt6::Network Qt6::Widgets Qt6::Test)
add_test(NAME kat500_advanced_widget_test COMMAND kat500_advanced_widget_test)
set_tests_properties(kat500_advanced_widget_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(kpa500_protocol_test
    tests/kpa500_protocol_test.cpp
    src/core/Kpa500Protocol.cpp
)
target_include_directories(kpa500_protocol_test PRIVATE src)
target_link_libraries(kpa500_protocol_test PRIVATE Qt6::Core)
add_test(NAME kpa500_protocol_test COMMAND kpa500_protocol_test)

# Socket-free priority mapping for the KPA500 status indicator (RFC #7092).
add_executable(kpa500_state_test
    tests/kpa500_state_test.cpp
)
target_include_directories(kpa500_state_test PRIVATE src)
target_link_libraries(kpa500_state_test PRIVATE Qt6::Core)
add_test(NAME kpa500_state_test COMMAND kpa500_state_test)

# Socket-free injected KPA500 transport: liveness and stale-snapshot recovery.
add_executable(kpa500_connection_test
    tests/kpa500_connection_test.cpp
    src/core/Kpa500Connection.cpp
    src/core/Kpa500Connection.h
    src/core/Kpa500Protocol.cpp
    src/core/Kpa500Maintenance.cpp
)
target_include_directories(kpa500_connection_test PRIVATE src)
target_link_libraries(kpa500_connection_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME kpa500_connection_test COMMAND kpa500_connection_test)

# Socket-free applet readback, TX controls, diagnostics and bounded history.
add_executable(kpa500_maintenance_test
    tests/kpa500_maintenance_test.cpp
    src/core/Kpa500Maintenance.cpp
)
target_include_directories(kpa500_maintenance_test PRIVATE src)
target_link_libraries(kpa500_maintenance_test PRIVATE Qt6::Core)
add_test(NAME kpa500_maintenance_test COMMAND kpa500_maintenance_test)

add_executable(kpa500_fault_history_test
    tests/kpa500_fault_history_test.cpp
    src/core/Kpa500FaultHistory.cpp
)
target_include_directories(kpa500_fault_history_test PRIVATE src)
target_link_libraries(kpa500_fault_history_test PRIVATE Qt6::Core)
add_test(NAME kpa500_fault_history_test COMMAND kpa500_fault_history_test)

add_executable(kpa500_advanced_widget_test
    tests/kpa500_advanced_widget_test.cpp
    src/gui/Kpa500AdvancedWidget.cpp
    src/core/Kpa500Connection.cpp
    src/core/Kpa500Connection.h
    src/core/Kpa500Protocol.cpp
    src/core/Kpa500Maintenance.cpp
    src/core/Kpa500FaultHistory.cpp
)
target_include_directories(kpa500_advanced_widget_test PRIVATE src)
target_link_libraries(kpa500_advanced_widget_test PRIVATE Qt6::Core Qt6::Network Qt6::Widgets Qt6::Test)
add_test(NAME kpa500_advanced_widget_test COMMAND kpa500_advanced_widget_test)
set_tests_properties(kpa500_advanced_widget_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(kpa500_applet_test
    tests/kpa500_applet_test.cpp
    $<TARGET_OBJECTS:aether_test_meter_model>
    src/gui/Kpa500Applet.cpp
    src/gui/CanonSurface.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    src/core/Kpa500Protocol.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(kpa500_applet_test PRIVATE src tests)
target_link_libraries(kpa500_applet_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
add_test(NAME kpa500_applet_test COMMAND kpa500_applet_test)
set_tests_properties(kpa500_applet_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")


add_executable(kpa1500_protocol_test
    tests/kpa1500_protocol_test.cpp
    src/core/Kpa1500Protocol.cpp
)
target_include_directories(kpa1500_protocol_test PRIVATE src)
target_link_libraries(kpa1500_protocol_test PRIVATE Qt6::Core)
add_test(NAME kpa1500_protocol_test COMMAND kpa1500_protocol_test)

# Socket-free state injection; production socket members remain unopened.
add_executable(kpa1500_tracking_state_test
    tests/kpa1500_tracking_state_test.cpp
    src/core/Kpa1500Connection.cpp
    src/core/Kpa1500Protocol.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(kpa1500_tracking_state_test PRIVATE src tests)
target_link_libraries(kpa1500_tracking_state_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME kpa1500_tracking_state_test COMMAND kpa1500_tracking_state_test)

add_executable(spe_legacy_protocol_test
    tests/spe_legacy_protocol_test.cpp
    src/core/SpeLegacyProtocol.cpp
    src/core/SpeProtocol.cpp
)
target_include_directories(spe_legacy_protocol_test PRIVATE src)
target_link_libraries(spe_legacy_protocol_test PRIVATE Qt6::Core)
add_test(NAME spe_legacy_protocol_test COMMAND spe_legacy_protocol_test)

add_executable(vkamp_protocol_test
    tests/vkamp_protocol_test.cpp
    src/core/VkampProtocol.cpp
)
target_include_directories(vkamp_protocol_test PRIVATE src)
target_link_libraries(vkamp_protocol_test PRIVATE Qt6::Core)
add_test(NAME vkamp_protocol_test COMMAND vkamp_protocol_test)

add_executable(rfkit_protocol_test
    tests/rfkit_protocol_test.cpp
    src/core/RfkitProtocol.cpp
)
target_include_directories(rfkit_protocol_test PRIVATE src)
target_link_libraries(rfkit_protocol_test PRIVATE Qt6::Core)
add_test(NAME rfkit_protocol_test COMMAND rfkit_protocol_test)

# VkampConnection against a stub amp on loopback -- the transport behaviour
# the pure-codec test above can't reach: the bypass/voltage safety interlock,
# the reset hold's exclusive claim on the wire, the command rate limiter,
# hostname resolution for the UDP telemetry port, and TX-gated telemetry
# expiry. Isolated settings dir per the CMake contract: LogManager pulls in
# AppSettings.
# Retained until the refusal/interlock assertions have a socket-free injected
# replacement; radiocert certifies positive effects, not refused commands.
add_executable(vkamp_connection_test
    tests/vkamp_connection_test.cpp
    src/core/VkampConnection.cpp
    src/core/VkampProtocol.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(vkamp_connection_test PRIVATE src tests)
target_link_libraries(vkamp_connection_test PRIVATE Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME vkamp_connection_test COMMAND vkamp_connection_test)
set_tests_properties(vkamp_connection_test PROPERTIES TIMEOUT 120)

# not registered: requires the externally supplied SmartSDR 4.2.18 MSI fixture (AETHERSDR_TEST_MSI).
add_executable(ole_compound_file_test
    tests/ole_compound_file_test.cpp
    src/core/OleCompoundFile.cpp
    src/core/CabExtractor.cpp
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(ole_compound_file_test PRIVATE src)
if (USE_SYSTEM_MSPACK)
    target_link_libraries(ole_compound_file_test PRIVATE Qt6::Core PkgConfig::libmspack)
else()
    target_link_libraries(ole_compound_file_test PRIVATE Qt6::Core mspack_static)
endif()
if(UNIX)
    target_link_libraries(ole_compound_file_test PRIVATE pthread)
endif()

add_executable(xvtr_policy_test
    tests/xvtr_policy_test.cpp
    src/models/XvtrPolicy.cpp
)
target_include_directories(xvtr_policy_test PRIVATE src)
target_link_libraries(xvtr_policy_test PRIVATE Qt6::Core)
add_test(NAME xvtr_policy_test COMMAND xvtr_policy_test)

# Client-side transverter RF<->IF translation for non-Flex backends
add_executable(client_transverter_test
    tests/client_transverter_test.cpp
    src/models/ClientTransverter.cpp
)
target_include_directories(client_transverter_test PRIVATE src)
target_link_libraries(client_transverter_test PRIVATE Qt6::Core)
add_test(NAME client_transverter_test COMMAND client_transverter_test)
# The same translation at the RadioModel seam (#6472): an injected backend
# records the IF it is tuned to and feeds reports back; the receive-only
# interlock and the tuner lockout are asserted on it. No sockets, never keys.
add_executable(client_transverter_seam_test tests/client_transverter_seam_test.cpp)
target_include_directories(client_transverter_seam_test PRIVATE src tests)
target_link_libraries(client_transverter_seam_test PRIVATE aethercore Qt6::Core)
add_test(NAME client_transverter_seam_test COMMAND client_transverter_seam_test)

# #3449 — VITA-49 waterfall tile frequency decode (no 1 GHz ceiling)
add_executable(vita_tile_frequency_test
    tests/vita_tile_frequency_test.cpp
)
target_include_directories(vita_tile_frequency_test PRIVATE src)
target_link_libraries(vita_tile_frequency_test PRIVATE Qt6::Core)
add_test(NAME vita_tile_frequency_test COMMAND vita_tile_frequency_test)

add_executable(frequency_entry_parser_test
    tests/frequency_entry_parser_test.cpp
    src/gui/FrequencyEntryParser.cpp
)
target_include_directories(frequency_entry_parser_test PRIVATE src)
target_link_libraries(frequency_entry_parser_test PRIVATE Qt6::Core)
add_test(NAME frequency_entry_parser_test COMMAND frequency_entry_parser_test)

add_executable(radio_status_ownership_test
    tests/radio_status_ownership_test.cpp
    src/core/backends/flex/CommandParser.cpp
)
target_include_directories(radio_status_ownership_test PRIVATE src)
target_link_libraries(radio_status_ownership_test PRIVATE Qt6::Core)

if(APPLE)
    add_executable(mac_nr_filter_test
        tests/mac_nr_filter_test.cpp
        src/core/MacNRFilter.cpp
    )
    target_include_directories(mac_nr_filter_test PRIVATE src)
    target_link_libraries(mac_nr_filter_test PRIVATE Qt6::Core "-framework Accelerate")
    add_test(NAME mac_nr_filter_test COMMAND mac_nr_filter_test)

    add_executable(mac_startup_abort_guard_test
        tests/mac_startup_abort_guard_test.cpp
        src/MacStartupAbortGuard.cpp
    )
    target_include_directories(mac_startup_abort_guard_test PRIVATE src)
    add_test(NAME mac_startup_abort_guard_test COMMAND mac_startup_abort_guard_test)
endif()

add_test(NAME radio_status_ownership_test COMMAND radio_status_ownership_test)

# ASR (RFC #4333). asr_gpu_probe_test, below, links ${_asr_whisper_link} and
# touches the ggml registry at runtime, so it also proves whisper.cpp links.
if (ENABLE_ASR)
    # Model manager: offline download/verify/failover test (file:// sources).
    add_executable(asr_model_manager_test
        tests/asr_model_manager_test.cpp
        src/asr/AsrModelCatalog.cpp
        src/asr/AsrModelManager.cpp
    )
    target_include_directories(asr_model_manager_test PRIVATE src)
    target_link_libraries(asr_model_manager_test PRIVATE Qt6::Core Qt6::Network Qt6::Concurrent)
    set_target_properties(asr_model_manager_test PROPERTIES AUTOMOC ON)
    add_test(NAME asr_model_manager_test COMMAND asr_model_manager_test)

    # #5443: capture the real multipart upload and inject replies without a socket.
    add_executable(asr_remote_backend_test tests/asr_remote_backend_test.cpp)
    target_link_libraries(asr_remote_backend_test PRIVATE aetherasr Qt6::Test)
    add_test(NAME asr_remote_backend_test COMMAND asr_remote_backend_test)
    set_tests_properties(asr_remote_backend_test PROPERTIES TIMEOUT 15)

    # VAD segmenter: pure C++, synthetic audio, no Qt/model.
    add_executable(asr_segmenter_test
        tests/asr_segmenter_test.cpp
        src/asr/AsrSegmenter.cpp
    )
    target_include_directories(asr_segmenter_test PRIVATE src)
    add_test(NAME asr_segmenter_test COMMAND asr_segmenter_test)

    add_executable(asr_live_preview_assembler_test
        tests/asr_live_preview_assembler_test.cpp
        src/asr/LivePreviewAssembler.cpp
    )
    target_include_directories(asr_live_preview_assembler_test PRIVATE src)
    target_link_libraries(asr_live_preview_assembler_test PRIVATE Qt6::Core)
    add_test(NAME asr_live_preview_assembler_test COMMAND asr_live_preview_assembler_test)

    # Engine live-preview plumbing with a fake recogniser and fake backend.
    add_executable(asr_live_preview_engine_test
        tests/asr_live_preview_engine_test.cpp
        src/asr/AsrEngine.cpp
        src/asr/AsrSegmenter.cpp
        src/asr/LivePreviewAssembler.cpp
        src/asr/SileroVad.cpp    # AsrEngine references it (stub without HAVE_ONNX)
        src/asr/Fbank.cpp
        src/asr/SpeakerEmbedder.cpp
        src/asr/SpeakerClusterer.cpp
        $<TARGET_OBJECTS:aether_test_resampler>
    )
    target_include_directories(asr_live_preview_engine_test PRIVATE src ${CMAKE_SOURCE_DIR}/third_party/r8brain)
    target_link_libraries(asr_live_preview_engine_test PRIVATE Qt6::Core Qt6::Test)
    set_target_properties(asr_live_preview_engine_test PROPERTIES AUTOMOC ON)
    add_test(NAME asr_live_preview_engine_test COMMAND asr_live_preview_engine_test)

    # sherpa-onnx live preview on a real recording and model; run by hand.
    add_executable(sherpa_live_preview_smoke tests/sherpa_live_preview_smoke.cpp) # not registered: manual, needs a recording and a streaming model
    target_link_libraries(sherpa_live_preview_smoke PRIVATE aetherasr Qt6::Core)

    # Engine orchestration: fake backend, worker thread, no whisper/model.
    add_executable(asr_engine_test
        tests/asr_engine_test.cpp
        src/asr/AsrEngine.cpp
        src/asr/AsrSegmenter.cpp
        src/asr/LivePreviewAssembler.cpp
        src/asr/SileroVad.cpp    # AsrEngine references it (stub without HAVE_ONNX)
        src/asr/Fbank.cpp
        src/asr/SpeakerEmbedder.cpp
        src/asr/SpeakerClusterer.cpp
        $<TARGET_OBJECTS:aether_test_resampler>
    )
    target_include_directories(asr_engine_test PRIVATE src ${CMAKE_SOURCE_DIR}/third_party/r8brain)
    target_link_libraries(asr_engine_test PRIVATE Qt6::Core Qt6::Test)
    set_target_properties(asr_engine_test PROPERTIES AUTOMOC ON)
    add_test(NAME asr_engine_test COMMAND asr_engine_test)

    # Tap-point selection (RFC #4861): real AudioEngine -> real AsrAudioTap ->
    # real AsrEngine, counting how much audio each point delivers. Needs both
    # libraries because the tap sits between them; AsrAudioTap.cpp is compiled
    # in directly because the GUI sources are not a library.
    add_executable(asr_audio_tap_test
        tests/asr_audio_tap_test.cpp
        src/gui/AsrAudioTap.cpp
    )
    target_include_directories(asr_audio_tap_test PRIVATE src tests)
    target_link_libraries(asr_audio_tap_test PRIVATE aethercore aetherasr Qt6::Core)
    set_target_properties(asr_audio_tap_test PROPERTIES AUTOMOC ON)
    add_test(NAME asr_audio_tap_test COMMAND asr_audio_tap_test)
    set_tests_properties(asr_audio_tap_test PROPERTIES TIMEOUT 120)

    add_executable(asr_native_receiver_test
        tests/asr_native_receiver_test.cpp
        src/gui/AsrAudioTap.cpp
    )
    target_include_directories(asr_native_receiver_test PRIVATE src tests)
    target_link_libraries(asr_native_receiver_test PRIVATE aethercore aetherasr Qt6::Core)
    set_target_properties(asr_native_receiver_test PROPERTIES AUTOMOC ON)
    add_test(NAME asr_native_receiver_test COMMAND asr_native_receiver_test)
    set_tests_properties(asr_native_receiver_test PROPERTIES TIMEOUT 120)

    # Silero VAD (ONNX) smoke test — only when ONNX Runtime is available; env-gated
    # on a model + WAV at run time (see the test's header), so it SKIPs otherwise.
    if(ORT_FOUND)
        add_executable(asr_silero_vad_test
            tests/asr_silero_vad_test.cpp
            src/asr/SileroVad.cpp
            src/asr/AsrSegmenter.cpp
        )
        target_include_directories(asr_silero_vad_test PRIVATE src ${ORT_INCLUDE_DIRS})
        target_compile_definitions(asr_silero_vad_test PRIVATE HAVE_ONNX)
        target_link_libraries(asr_silero_vad_test PRIVATE ${ORT_LIBRARIES})
        add_test(NAME asr_silero_vad_test COMMAND asr_silero_vad_test)
    endif()

    # Speaker clustering: pure-C++ unit test (no ONNX), always runs.
    add_executable(asr_speaker_clusterer_test
        tests/asr_speaker_clusterer_test.cpp
        src/asr/SpeakerClusterer.cpp
    )
    target_include_directories(asr_speaker_clusterer_test PRIVATE src)
    add_test(NAME asr_speaker_clusterer_test COMMAND asr_speaker_clusterer_test)

    # Speaker embedder (Fbank + ONNX) end-to-end — only with ONNX Runtime; env-
    # gated on a model + two speaker WAVs, so it SKIPs otherwise.
    if(ORT_FOUND)
        add_executable(asr_speaker_embedder_test
            tests/asr_speaker_embedder_test.cpp
            src/asr/SpeakerEmbedder.cpp
            src/asr/Fbank.cpp
            src/asr/SpeakerClusterer.cpp
        )
        target_include_directories(asr_speaker_embedder_test PRIVATE src ${ORT_INCLUDE_DIRS})
        target_compile_definitions(asr_speaker_embedder_test PRIVATE HAVE_ONNX)
        target_link_libraries(asr_speaker_embedder_test PRIVATE ${ORT_LIBRARIES})
        add_test(NAME asr_speaker_embedder_test COMMAND asr_speaker_embedder_test)
    endif()

    # sherpa-onnx backend end-to-end — only when sherpa-onnx is available; env-
    # gated on a model dir + WAV, so it SKIPs otherwise.
    if(SHERPA_FOUND)
        add_executable(asr_sherpa_backend_test
            tests/asr_sherpa_backend_test.cpp
            src/asr/SherpaOnnxBackend.cpp
        )
        target_include_directories(asr_sherpa_backend_test PRIVATE src ${SHERPA_INCLUDE_DIRS})
        target_compile_definitions(asr_sherpa_backend_test PRIVATE HAVE_SHERPA)
        target_link_libraries(asr_sherpa_backend_test PRIVATE Qt6::Core ${SHERPA_LIBRARIES})
        add_test(NAME asr_sherpa_backend_test COMMAND asr_sherpa_backend_test)
    endif()

    # Real whisper inference on a model+clip. Exits 77 (ctest SKIP) unless
    # AETHER_ASR_TEST_MODEL and AETHER_ASR_TEST_PCM are set, so CI stays offline.
    add_executable(asr_whisper_backend_test
        tests/asr_whisper_backend_test.cpp
        src/asr/WhisperAsrBackend.cpp
    )
    target_include_directories(asr_whisper_backend_test PRIVATE src)
    target_link_libraries(asr_whisper_backend_test PRIVATE Qt6::Core ${_asr_whisper_link})
    add_test(NAME asr_whisper_backend_test COMMAND asr_whisper_backend_test)
    set_tests_properties(asr_whisper_backend_test PROPERTIES SKIP_RETURN_CODE 77)
    if (_asr_metal_precompile)
        target_compile_definitions(asr_whisper_backend_test PRIVATE AETHER_ASR_METAL_PRECOMPILED=1)
    endif()

    # GPU probe must return promptly, and must keep Metal off Intel Macs on the
    # source-embed fallback build (#4535: the probe used to run Apple's runtime
    # shader compiler on the calling thread, which can live-lock there). The
    # define has to match aetherasr's or the test asserts the wrong branch.
    add_executable(asr_gpu_probe_test
        tests/asr_gpu_probe_test.cpp
        src/asr/WhisperAsrBackend.cpp
    )
    target_include_directories(asr_gpu_probe_test PRIVATE src)
    target_link_libraries(asr_gpu_probe_test PRIVATE Qt6::Core ${_asr_whisper_link})
    add_test(NAME asr_gpu_probe_test COMMAND asr_gpu_probe_test)
    set_tests_properties(asr_gpu_probe_test PROPERTIES TIMEOUT 180)
    if (_asr_metal_precompile)
        target_compile_definitions(asr_gpu_probe_test PRIVATE AETHER_ASR_METAL_PRECOMPILED=1)
    endif()

    # Remote backend: offline round-trip against a local mock HTTP endpoint.

    # Copy Assist audio tap: which RX source it follows, and the stereo→mono
    # collapse including the non-finite guard. The policy is header-only, so
    # this needs no AudioEngine — which cannot be built headless anyway (#4486).
    add_executable(asr_tap_policy_test tests/asr_tap_policy_test.cpp)
    target_include_directories(asr_tap_policy_test PRIVATE src)
    target_link_libraries(asr_tap_policy_test PRIVATE Qt6::Core)
    add_test(NAME asr_tap_policy_test COMMAND asr_tap_policy_test)

    # Copy Assist panel: offscreen UI test of confidence color-coding + controls.
    add_executable(copy_assist_panel_test
        tests/copy_assist_panel_test.cpp
        src/gui/CopyAssistPanel.cpp
    )
    target_include_directories(copy_assist_panel_test PRIVATE src)
    target_link_libraries(copy_assist_panel_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
    set_target_properties(copy_assist_panel_test PROPERTIES AUTOMOC ON)
    add_test(NAME copy_assist_panel_test COMMAND copy_assist_panel_test)
    set_tests_properties(copy_assist_panel_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    # Real controller failure signals; no sockets, downloads, inference or radio.
    add_executable(copy_assist_failure_test
        tests/copy_assist_failure_test.cpp
        src/gui/CopyAssistController.cpp
        src/gui/CopyAssistPanel.cpp
        src/gui/CopyAssistSettings.cpp
        src/gui/CopyAssistSettingsDialog.cpp
        src/gui/AsrAudioTap.cpp
        src/gui/ControlAvailabilityRegistry.cpp
        $<TARGET_OBJECTS:aether_test_persistent_dialog>
        $<TARGET_OBJECTS:aether_test_canon_window>
        $<TARGET_OBJECTS:aether_test_frameless_resizer>
        $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    )
    add_dependencies(copy_assist_failure_test aether_build_identity)
    target_include_directories(copy_assist_failure_test PRIVATE src "${AETHER_BUILD_ID_DIR}")
    target_link_libraries(copy_assist_failure_test PRIVATE
        aetherdesktop_support aetherasr Qt6::Concurrent Qt6::Test)
    set_target_properties(copy_assist_failure_test PROPERTIES AUTOMOC ON)
    add_test(NAME copy_assist_failure_test COMMAND copy_assist_failure_test)
    set_tests_properties(copy_assist_failure_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    # Copy Assist settings dialog: offscreen UI test of the model + GPU pickers.
    add_executable(copy_assist_settings_dialog_test
        tests/copy_assist_settings_dialog_test.cpp
        src/gui/CopyAssistSettingsDialog.cpp
        src/gui/CopyAssistSettings.cpp
        $<TARGET_OBJECTS:aether_test_persistent_dialog>
        $<TARGET_OBJECTS:aether_test_canon_window>
        $<TARGET_OBJECTS:aether_test_frameless_resizer>
        $<TARGET_OBJECTS:aether_test_frameless_title_bar>
        $<TARGET_OBJECTS:aether_test_theme_manager>
        $<TARGET_OBJECTS:aether_test_theme_seed>
        $<TARGET_OBJECTS:aether_test_settings>
        $<TARGET_OBJECTS:aether_test_log_manager>
        $<TARGET_OBJECTS:aether_test_async_log_writer>
    )
    target_include_directories(copy_assist_settings_dialog_test PRIVATE src)
    target_link_libraries(copy_assist_settings_dialog_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
    set_target_properties(copy_assist_settings_dialog_test PROPERTIES AUTOMOC ON)
    add_test(NAME copy_assist_settings_dialog_test COMMAND copy_assist_settings_dialog_test)
    set_tests_properties(copy_assist_settings_dialog_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

# Approved V12 cross-needle meter construction: versioned face resource,
# two-pivot mechanics, SWR math/guide registration, RX parking and rendering.
add_executable(cross_needle_meter_test
    tests/cross_needle_meter_test.cpp
    src/gui/AnalogMeterFaceTheme.cpp
    src/gui/CrossNeedleMeterGeometry.cpp
    src/gui/CrossNeedleMeterWidget.cpp
    src/gui/CrossNeedleRangeSelector.cpp
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(cross_needle_meter_test PRIVATE src)
target_link_libraries(cross_needle_meter_test PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets
)
set_target_properties(cross_needle_meter_test PROPERTIES AUTOMOC ON)
add_test(NAME cross_needle_meter_test COMMAND cross_needle_meter_test)
set_tests_properties(cross_needle_meter_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Passive amplifier (no data link): output estimate, band windows, settings
# round trip, bundled presets and the shared-meter source priority. No sockets.
add_executable(passive_amp_model_test
    tests/passive_amp_model_test.cpp
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(passive_amp_model_test PRIVATE src tests)
target_link_libraries(passive_amp_model_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME passive_amp_model_test COMMAND passive_amp_model_test)

# The HL2 holds every drive path under the passive amplifier's drive ceiling,
# read on the EP2 drive bytes. Socket-free, nothing keyed on air.
add_executable(hl2_drive_ceiling_test tests/hl2_drive_ceiling_test.cpp)
target_include_directories(hl2_drive_ceiling_test PRIVATE src tests)
target_link_libraries(hl2_drive_ceiling_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME hl2_drive_ceiling_test COMMAND hl2_drive_ceiling_test)

# CAT, rigctl, TCI and TransmitModel drive edits reach the one backend verb the
# ceiling holds; backends without a watts-to-drive mapping hold nothing.
add_executable(transmit_drive_ceiling_seam_test tests/transmit_drive_ceiling_seam_test.cpp)
target_include_directories(transmit_drive_ceiling_seam_test PRIVATE src tests)
target_link_libraries(transmit_drive_ceiling_seam_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME transmit_drive_ceiling_seam_test COMMAND transmit_drive_ceiling_seam_test)

# Passive amplifier form, applet and the estimated/measured mark on the shared
# TX meters, offscreen. No sockets, no radio.
add_executable(passive_amp_gui_test
    tests/passive_amp_gui_test.cpp
    src/gui/PassiveAmpApplet.cpp
    src/gui/PassiveAmpSettingsWidget.cpp
    src/models/PassiveAmpModel.cpp
    src/gui/AnalogMeterFaceTheme.cpp
    src/models/RadioSwrValidityFilter.cpp
    src/gui/MultiScaleMeterFace.cpp
    src/gui/SMeterGeometry.cpp
    src/gui/SMeterWidget.cpp
    src/gui/CrossNeedleMeterGeometry.cpp
    src/gui/CrossNeedleMeterWidget.cpp
    src/gui/CrossNeedleRangeSelector.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(passive_amp_gui_test PRIVATE src tests)
target_link_libraries(passive_amp_gui_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
set_target_properties(passive_amp_gui_test PROPERTIES AUTOMOC ON)
add_test(NAME passive_amp_gui_test COMMAND passive_amp_gui_test)
set_tests_properties(passive_amp_gui_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The passive amplifier row on Radio Setup -> Peripherals: Add, its form page
# without connection controls, the list line. Offscreen, no sockets, no radio.
add_executable(passive_amp_peripherals_test
    tests/passive_amp_peripherals_test.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_rtl_receiver_settings_widget>
    $<TARGET_OBJECTS:aether_test_ntp_sources_page>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_radio_setup_dialog_peripherals>
    $<TARGET_OBJECTS:aether_test_passive_amp_settings_widget>
    $<TARGET_OBJECTS:aether_test_antenna_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_tuner_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_power_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_kxpa100_advanced_widget>
    $<TARGET_OBJECTS:aether_test_kat500_advanced_widget>
    $<TARGET_OBJECTS:aether_test_kpa500_advanced_widget>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_kiwi_public_receiver_picker>
    src/gui/GuardedSlider.h
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(passive_amp_peripherals_test PRIVATE src tests)
target_link_libraries(passive_amp_peripherals_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
set_target_properties(passive_amp_peripherals_test PROPERTIES AUTOMOC ON)
add_test(NAME passive_amp_peripherals_test COMMAND passive_amp_peripherals_test)
set_tests_properties(passive_amp_peripherals_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# Shared meter source and power range must follow the same hardware selection.
add_executable(kat500_meter_source_test tests/kat500_meter_source_test.cpp)
target_include_directories(kat500_meter_source_test PRIVATE src)
add_test(NAME kat500_meter_source_test COMMAND kat500_meter_source_test)

# Versioned standard S-meter face: responsive geometry, calibrated mappings,
# resource validation/fallback, and offscreen rendering of every meter mode.
add_executable(s_meter_geometry_test
    tests/s_meter_geometry_test.cpp
    src/gui/AnalogMeterFaceTheme.cpp
    src/models/RadioSwrValidityFilter.cpp
    src/gui/MultiScaleMeterFace.cpp
    src/gui/SMeterGeometry.cpp
    src/gui/SMeterWidget.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(s_meter_geometry_test PRIVATE src)
target_link_libraries(s_meter_geometry_test PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets
)
set_target_properties(s_meter_geometry_test PROPERTIES AUTOMOC ON)
add_test(NAME s_meter_geometry_test COMMAND s_meter_geometry_test)
set_tests_properties(s_meter_geometry_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(hgauge_range_test
    tests/hgauge_range_test.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(hgauge_range_test PRIVATE src src/gui)
target_link_libraries(hgauge_range_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
set_target_properties(hgauge_range_test PROPERTIES AUTOMOC ON)
add_test(NAME hgauge_range_test COMMAND hgauge_range_test)
# AETHER_AUTOMATION is NOT set here on purpose — the test qputenv()s it itself,
# before the first HGauge caches the gate, so running the binary directly
# exercises the same assertions ctest does.
set_tests_properties(hgauge_range_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# HGauge hover readout (#3936 follow-up): exactly one badge on screen across a
# meter-to-meter traverse, and it releases itself even if the leaveEvent is
# dropped and the meter keeps updating.
add_executable(hgauge_hover_popup_test
    tests/hgauge_hover_popup_test.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(hgauge_hover_popup_test PRIVATE src src/gui)
target_link_libraries(hgauge_hover_popup_test PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets)
set_target_properties(hgauge_hover_popup_test PROPERTIES AUTOMOC ON)
add_test(NAME hgauge_hover_popup_test COMMAND hgauge_hover_popup_test)
set_tests_properties(hgauge_hover_popup_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(hgauge_a11y_test
    tests/hgauge_a11y_test.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(hgauge_a11y_test PRIVATE src)
target_link_libraries(hgauge_a11y_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
add_test(NAME hgauge_a11y_test COMMAND hgauge_a11y_test)
set_tests_properties(hgauge_a11y_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    SKIP_RETURN_CODE 77)

# RangeSlider accessibility announcements (#4565): arrow-key bursts debounce to
# one settled announcement, while discrete handle-focus moves announce
# immediately instead of being swallowed by that debounce.
add_executable(range_slider_a11y_test
    tests/range_slider_a11y_test.cpp
    src/gui/RangeSlider.cpp
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(range_slider_a11y_test PRIVATE src)
target_link_libraries(range_slider_a11y_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets
)
set_target_properties(range_slider_a11y_test PROPERTIES AUTOMOC ON)
add_test(NAME range_slider_a11y_test COMMAND range_slider_a11y_test)
# Exit 77 == "no accessibility backend on this platform", not a failure. Qt
# refuses QAccessible::setActive(true) under the headless plugins, so the
# announcements this test asserts can never be emitted. See #4360.
set_tests_properties(range_slider_a11y_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    SKIP_RETURN_CODE 77)

# RangeSlider minimum gap (#5745): with a gap set, a handle moved into it
# pushes the other one; without one a handle stops at the other. Socket-free.
add_executable(range_slider_gap_test
    tests/range_slider_gap_test.cpp
    src/gui/RangeSlider.cpp
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(range_slider_gap_test PRIVATE src)
target_link_libraries(range_slider_gap_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets
)
set_target_properties(range_slider_gap_test PROPERTIES AUTOMOC ON)
add_test(NAME range_slider_gap_test COMMAND range_slider_gap_test)
set_tests_properties(range_slider_gap_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# RelayBar accessibility announcements (#4565): an ATU sweep debounces to one
# settled position, and the last-published value is forgotten on focus loss so
# a position that moved while unfocused is still announced when it returns.
# HGauge.h is listed so AUTOMOC picks up RelayBar's Q_OBJECT (header-only class).
add_executable(relay_bar_a11y_test
    tests/relay_bar_a11y_test.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    src/gui/HGauge.h
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(relay_bar_a11y_test PRIVATE src)
target_link_libraries(relay_bar_a11y_test PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets
)
set_target_properties(relay_bar_a11y_test PROPERTIES AUTOMOC ON)
add_test(NAME relay_bar_a11y_test COMMAND relay_bar_a11y_test)
# Exit 77 == no accessibility backend; see range_slider_a11y_test above.
set_tests_properties(relay_bar_a11y_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    SKIP_RETURN_CODE 77)

# TGXL front-panel widgets — the presentation TunerApplet switches to when
# popped out or placed on the canvas. Pins that a missing reading renders as
# N/A rather than stale, and that RelayDial carries RelayBar's announcement
# debounce (#4565). ThemeManager is linked for the dial's painted colours.
add_executable(tgxl_panel_widgets_test
    tests/tgxl_panel_widgets_test.cpp
    src/gui/AccessoryPanelWidgets.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(tgxl_panel_widgets_test PRIVATE src)
target_link_libraries(tgxl_panel_widgets_test PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets
)
set_target_properties(tgxl_panel_widgets_test PROPERTIES AUTOMOC ON)
add_test(NAME tgxl_panel_widgets_test COMMAND tgxl_panel_widgets_test)
# Exit 77 == no accessibility backend; see relay_bar_a11y_test above.
set_tests_properties(tgxl_panel_widgets_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    SKIP_RETURN_CODE 77)

# The automation tree must redact a credential even when the user clicks Show.
add_executable(automation_sensitive_line_edit_test
    tests/automation_sensitive_line_edit_test.cpp)
target_include_directories(automation_sensitive_line_edit_test PRIVATE src)
target_link_libraries(automation_sensitive_line_edit_test PRIVATE Qt6::Core Qt6::Widgets)
add_test(NAME automation_sensitive_line_edit_test COMMAND automation_sensitive_line_edit_test)
set_tests_properties(automation_sensitive_line_edit_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Direct automation command dispatch captures a sensitive QWidget; no socket.
add_executable(automation_sensitive_grab_command_test
    tests/automation_sensitive_grab_command_test.cpp)
target_include_directories(automation_sensitive_grab_command_test PRIVATE src tests)
target_link_libraries(automation_sensitive_grab_command_test PRIVATE aethercore Qt6::Widgets)
add_test(NAME automation_sensitive_grab_command_test COMMAND automation_sensitive_grab_command_test)
set_tests_properties(automation_sensitive_grab_command_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Production Peripherals dialog with an in-memory credential-store adapter.
# Connect is clicked only for an invalid code, which returns before QTcpSocket;
# target-switch ordering uses an injected callback and binds no socket.
add_executable(peripheral_auth_dialog_test
    tests/peripheral_auth_dialog_test.cpp
    tests/fakes/PeripheralAuthStoreFake.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    src/gui/RadioSetupDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    src/gui/RtlReceiverSettingsWidget.cpp
    src/gui/NtpSourcesPage.cpp
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    src/gui/ControlAvailabilityRegistry.cpp
    src/gui/RadioSetupDialog_Peripherals.cpp
    src/gui/PassiveAmpSettingsWidget.cpp
    src/gui/AntennaGeniusSetupDialog.cpp
    src/gui/TunerGeniusSetupDialog.cpp
    src/gui/PowerGeniusSetupDialog.cpp
    src/gui/Kxpa100AdvancedWidget.cpp
    src/gui/Kat500AdvancedWidget.cpp  # Kat500Model links through aetherdesktop_support -> aethercore
    src/gui/Kpa500AdvancedWidget.cpp
    src/gui/AntennaGeniusApplet.cpp
    src/gui/ShackSwitchApplet.cpp
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    src/gui/KiwiPublicReceiverPicker.cpp
    src/gui/GuardedSlider.h)
target_include_directories(peripheral_auth_dialog_test PRIVATE tests/fakes src tests)
target_link_libraries(peripheral_auth_dialog_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
set_target_properties(peripheral_auth_dialog_test PROPERTIES AUTOMOC ON)
foreach(_case IN ITEMS automatic removal auth-read manual-recovery external-ag
        discovery availability discovered-recovery interaction ag-antenna-status
        ag-discovered-devices ag-antenna-selection-mode ss-antenna-refusal)
    add_test(NAME peripheral_auth_dialog_${_case}_test
        COMMAND peripheral_auth_dialog_test --case=${_case})
    set_tests_properties(peripheral_auth_dialog_${_case}_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
endforeach()

# Antenna Genius setup window against an in-memory device behind the model's
# command writer: reads, minimal writes, read-back, refusals. Binds no socket.
add_executable(antenna_genius_setup_test
    tests/antenna_genius_setup_test.cpp
    $<TARGET_OBJECTS:aether_test_antenna_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>)
target_include_directories(antenna_genius_setup_test PRIVATE src tests)
target_link_libraries(antenna_genius_setup_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME antenna_genius_setup_test COMMAND antenna_genius_setup_test)
set_tests_properties(antenna_genius_setup_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# LP-100A settings window against an in-memory meter. Binds no port or socket.
add_executable(lp100a_settings_dialog_test
    tests/lp100a_settings_dialog_test.cpp
    src/gui/LpMeterApplet.cpp
    src/gui/LpMeterSettingsDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>)
target_include_directories(lp100a_settings_dialog_test PRIVATE src tests)
target_link_libraries(lp100a_settings_dialog_test PRIVATE
    aetherdesktop_support Qt6::Widgets)
set_target_properties(lp100a_settings_dialog_test PROPERTIES AUTOMOC ON)
add_test(NAME lp100a_settings_dialog_test COMMAND lp100a_settings_dialog_test)
set_tests_properties(lp100a_settings_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# Tuner Genius XL setup window against an in-memory tuner behind the
# connection's command writer. Binds no socket.
add_executable(tuner_genius_setup_test
    tests/tuner_genius_setup_test.cpp
    $<TARGET_OBJECTS:aether_test_tuner_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>)
target_include_directories(tuner_genius_setup_test PRIVATE src tests)
target_link_libraries(tuner_genius_setup_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME tuner_genius_setup_test COMMAND tuner_genius_setup_test)
set_tests_properties(tuner_genius_setup_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# Power Genius XL setup window against an in-memory amplifier behind the
# connection's command writer: reads, writes, save and restart. Binds no socket.
add_executable(power_genius_setup_test
    tests/power_genius_setup_test.cpp
    $<TARGET_OBJECTS:aether_test_power_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_antenna_genius_setup_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>)
target_include_directories(power_genius_setup_test PRIVATE src tests)
target_link_libraries(power_genius_setup_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME power_genius_setup_test COMMAND power_genius_setup_test)
set_tests_properties(power_genius_setup_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# The 4O3A utility's settings file: parser bounds and exact output; no socket.
add_executable(antenna_genius_settings_file_test
    tests/antenna_genius_settings_file_test.cpp
    src/models/AntennaGeniusSettingsFile.cpp)
target_include_directories(antenna_genius_settings_file_test PRIVATE src)
target_compile_definitions(antenna_genius_settings_file_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(antenna_genius_settings_file_test PRIVATE Qt6::Core)
add_test(NAME antenna_genius_settings_file_test COMMAND antenna_genius_settings_file_test)

# Production Keychain adapter with an in-memory job double; no OS vault or socket.
add_executable(peripheral_auth_keychain_test
    tests/peripheral_auth_keychain_test.cpp
    tests/fakes/qt6keychain/keychain.h
    src/gui/PeripheralAuthStore.cpp)
target_include_directories(peripheral_auth_keychain_test BEFORE PRIVATE tests/fakes src)
target_compile_definitions(peripheral_auth_keychain_test PRIVATE HAVE_KEYCHAIN)
target_link_libraries(peripheral_auth_keychain_test PRIVATE Qt6::Core Qt6::Network)
set_target_properties(peripheral_auth_keychain_test PROPERTIES AUTOMOC ON)
add_test(NAME peripheral_auth_keychain_test COMMAND peripheral_auth_keychain_test)

# Captured TGXL/PGXL auth frames and AG protocol guards, injected without a socket.
add_executable(peripheral_auth_handshake_test
    tests/peripheral_auth_handshake_test.cpp
    src/gui/PeripheralAuthStore.cpp
    src/core/TgxlConnection.cpp
    src/core/PgxlConnection.cpp
    src/models/AntennaGeniusModel.cpp
    src/models/AmpModel.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(peripheral_auth_handshake_test PRIVATE src tests)
target_link_libraries(peripheral_auth_handshake_test PRIVATE
    Qt6::Core Qt6::Network Qt6::Test)
set_target_properties(peripheral_auth_handshake_test PROPERTIES AUTOMOC ON)
add_test(NAME peripheral_auth_handshake_test COMMAND peripheral_auth_handshake_test)

# The PGXL's direct port-9008 protocol — the per-port block (band, bias
# profile, source radio), the state word the keying lamps are derived from,
# and the `M|<text>` alert frame — with captured frames fed through an
# injected transport. Binds no socket.
add_executable(pgxl_direct_protocol_test
    tests/pgxl_direct_protocol_test.cpp
    src/core/PgxlConnection.cpp
    src/models/AmpModel.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(pgxl_direct_protocol_test PRIVATE src)
target_link_libraries(pgxl_direct_protocol_test PRIVATE Qt6::Core Qt6::Network Qt6::Test)
set_target_properties(pgxl_direct_protocol_test PROPERTIES AUTOMOC ON)
add_test(NAME pgxl_direct_protocol_test COMMAND pgxl_direct_protocol_test)

# The PGXL front-panel presentation: which controls each presentation shows,
# what the port strips report, and that the panel's floor does not ratchet.
# Status frames reach the model through an injected transport; binds no socket.
add_executable(pgxl_panel_test
    tests/pgxl_panel_test.cpp
    $<TARGET_OBJECTS:aether_test_resources>
    src/gui/AmpApplet.cpp
    src/gui/containers/ContainerTitleBar.cpp
    src/gui/AccessoryPanelWidgets.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    src/models/AmpModel.cpp
    src/core/PgxlConnection.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(pgxl_panel_test PRIVATE src tests)
target_link_libraries(pgxl_panel_test PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Test
)
set_target_properties(pgxl_panel_test PROPERTIES AUTOMOC ON)
add_test(NAME pgxl_panel_test COMMAND pgxl_panel_test)
# Exit 77 == no scratch settings home could be created.
set_tests_properties(pgxl_panel_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    SKIP_RETURN_CODE 77)

# The TGXL's direct port-9010 protocol — alert frames (`M|<text>`, empty body
# clears) and the per-port status block — fed through an injected transport;
# binds no socket. Frames are verbatim from a TunerGeniusDesk capture
# (fw 1.2.17).
add_executable(tgxl_direct_protocol_test
    tests/tgxl_direct_protocol_test.cpp
    src/core/TgxlConnection.cpp
    src/models/TunerModel.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(tgxl_direct_protocol_test PRIVATE src)
target_link_libraries(tgxl_direct_protocol_test PRIVATE Qt6::Core Qt6::Network Qt6::Test)
set_target_properties(tgxl_direct_protocol_test PROPERTIES AUTOMOC ON)
add_test(NAME tgxl_direct_protocol_test COMMAND tgxl_direct_protocol_test)

# Docked/expanded parity for the TGXL applet: the split is presentation only,
# so the rail tile must still gain STOP-while-tuning and the full-width alert
# banner. What the rail deliberately omits is not asserted.
add_executable(tgxl_docked_parity_test
    tests/tgxl_docked_parity_test.cpp
    src/gui/TunerApplet.cpp
    src/gui/containers/ContainerTitleBar.cpp
    src/gui/AccessoryPanelWidgets.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    src/models/TunerModel.cpp
    $<TARGET_OBJECTS:aether_test_meter_model>
    src/models/BandSettings.cpp
    src/core/TgxlConnection.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(tgxl_docked_parity_test PRIVATE src)
target_link_libraries(tgxl_docked_parity_test PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network
)
set_target_properties(tgxl_docked_parity_test PROPERTIES AUTOMOC ON)
add_test(NAME tgxl_docked_parity_test COMMAND tgxl_docked_parity_test)
set_tests_properties(tgxl_docked_parity_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# TGXL antenna names: socket-free parse and TunerApplet wiring.
# Injects antenna R-frames via the processLine() test seam; covers the happy
# path, missing keys, length cap, ampersand escaping, and disconnect reset.
add_executable(tgxl_antenna_names_test
    tests/tgxl_antenna_names_test.cpp
    src/gui/TunerApplet.cpp
    src/gui/containers/ContainerTitleBar.cpp
    src/gui/AccessoryPanelWidgets.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    src/models/TunerModel.cpp
    $<TARGET_OBJECTS:aether_test_meter_model>
    src/models/BandSettings.cpp
    src/core/TgxlConnection.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(tgxl_antenna_names_test PRIVATE src)
target_link_libraries(tgxl_antenna_names_test PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network
)
set_target_properties(tgxl_antenna_names_test PROPERTIES AUTOMOC ON)
add_test(NAME tgxl_antenna_names_test COMMAND tgxl_antenna_names_test)
set_tests_properties(tgxl_antenna_names_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# TGXL applet port strips and STANDBY ordering: the relay path claims no
# trigger mode it cannot know ("RF SENSE"), and BYPASS -> STANDBY commands
# operate first so the radio's in-between status already reads STANDBY.
add_executable(tgxl_applet_ports_test
    tests/tgxl_applet_ports_test.cpp
    src/gui/TunerApplet.cpp
    src/gui/containers/ContainerTitleBar.cpp
    src/gui/AccessoryPanelWidgets.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    src/models/TunerModel.cpp
    $<TARGET_OBJECTS:aether_test_meter_model>
    src/models/BandSettings.cpp
    src/core/TgxlConnection.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(tgxl_applet_ports_test PRIVATE src tests)
target_link_libraries(tgxl_applet_ports_test PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network
)
set_target_properties(tgxl_applet_ports_test PROPERTIES AUTOMOC ON)
add_test(NAME tgxl_applet_ports_test COMMAND tgxl_applet_ports_test)
set_tests_properties(tgxl_applet_ports_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(fm_tone_presentation_test
    tests/fm_tone_presentation_test.cpp
)
target_include_directories(fm_tone_presentation_test PRIVATE src)
target_link_libraries(fm_tone_presentation_test PRIVATE Qt6::Core)
add_test(NAME fm_tone_presentation_test COMMAND fm_tone_presentation_test)

# `get rhi` native-widget topology contract (#4339): the native QRhi leaf,
# ancestor-isolation attribute, and native-ancestor count reported to agents.
add_executable(native_widget_topology_test
    tests/native_widget_topology_test.cpp
)
target_include_directories(native_widget_topology_test PRIVATE src)
target_link_libraries(native_widget_topology_test PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets
)
add_test(NAME native_widget_topology_test COMMAND native_widget_topology_test)
set_tests_properties(native_widget_topology_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Windows Store publication policy: socket-free PowerShell with an injected
# CLI command. Runs in the full suite wherever PowerShell is installed and in
# Windows Installer before packaging. The frozen per-PR CTest gate is unchanged.
# pwsh first: the suite is developed and verified on PowerShell 7, and on a
# Windows box `powershell` would otherwise silently select 5.1 instead.
find_program(AETHER_POWERSHELL_EXECUTABLE NAMES pwsh powershell)
if(AETHER_POWERSHELL_EXECUTABLE)
    add_test(NAME windows_store_policy
             COMMAND ${AETHER_POWERSHELL_EXECUTABLE} -NoProfile -ExecutionPolicy Bypass
                     -File ${CMAKE_CURRENT_SOURCE_DIR}/tests/windows_store_policy_test.ps1)
endif()

# MCP server field-mapping / protocol regression test (#4177). Pure Python,
# no app or Qt needed — guards the schema ↔ bridge verb field mapping.
find_program(PYTHON3_EXECUTABLE NAMES python3 python)
if(PYTHON3_EXECUTABLE)
    if(APPLE)
        # Socket-free CMake fixtures compile/sign binaries but never execute them.
        add_test(NAME macos_development_signing_test
                 COMMAND ${PYTHON3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_macos_development_signing.py)
        set_tests_properties(macos_development_signing_test PROPERTIES TIMEOUT 60)
    endif()
    # Socket-free Ninja graph fixtures; no compiler or application is executed.
    add_test(NAME codeql_coverage_guard
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_check_codeql_coverage.py)
    # The AppImage legs' glibc-floor gate (tools/check_appimage_abi.py), from
    # injected readelf reports plus one real DT_RELR ELF where cc can link it.
    # No sockets.
    add_test(NAME appimage_abi_check_test
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_check_appimage_abi.py)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # packaging/linux/AppRun's host-or-bundled libstdc++ choice, run in a
        # scratch tree with stand-in libraries and a stub ldconfig. No sockets.
        add_test(NAME apprun_runtime_choice_test
                 COMMAND ${PYTHON3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/apprun_runtime_choice_test.py)
    endif()
    add_test(NAME aether_mcp_field_mapping
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_aether_mcp.py)
    # External persistence supervisor policies: data-only fixtures, no radio peer/socket.
    add_test(NAME radiocert_persist_policy
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_radiocert_persist.py)
    add_test(NAME automation_probe_field_mapping
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_automation_probe.py)
    # Tailnet shim discovery helper: relay framing over a socket pair, and a
    # loopback broadcast. No shim or radio. Sockets, all on ephemeral ports
    # and none reaching beyond this machine: a UDP 127.0.0.1 listener; TCP
    # 127.0.0.1 listeners, one in a subprocess standing in for the shim's
    # feed (a hello and its answer, no radio protocol); on Windows only, two
    # UDP 0.0.0.0 listeners sharing one port (SO_REUSEADDR) for a
    # 127.255.255.255 broadcast. A failed bind raises at once and each read
    # has a timeout (2 s; 10 s for the subprocess), so it fails fast.
    add_test(NAME tailnet_discovery_helper
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/flex-tailnet-shim/test_discovery_helper.py)
    add_test(NAME tx_meter_safety
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_tx_meter_test.py)
    # The #5262 M2 boolean ratchet's PARSER (#5727). direct_bool_fields() is a
    # pure text -> names function, so the shapes that break it are synthetic
    # headers rather than a build: an accessor beside a field used to delete the
    # next bool from the count, and a bool added after one was never seen at
    # all. Running the checker against the real header cannot see either —
    # which is how the bug survived two review rounds on #5619.
    add_test(NAME rtl_package_closure_test
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_check_rtl_package.py)
    # not registered: opt-in reproducer for the RTL async cancellation
    # lifetime fix (#7397). It compiles the pinned, patched librtlsdr.c
    # against an injected libusb (no device, no socket), and only the release
    # recipes fetch that source into .rtl-deps-build. Build this target by
    # name after scripts/setup/setup-rtl-deps.* has run; it exits 77 without
    # the sources. See docs/rtl-release-packaging.md.
    set(rtl_async_sanitizer)
    if(NOT WIN32)
        set(rtl_async_sanitizer --sanitize)
    endif()
    add_custom_target(rtl_async_cancellation_test
        COMMAND ${PYTHON3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/scripts/setup/test-rtl-async-cancellation.py
                ${rtl_async_sanitizer}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        USES_TERMINAL
        VERBATIM)
    add_test(NAME capability_record_parser
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_check_capability_records.py)
    # RxApplet/VfoWidget are full-desktop translation units with no practical
    # unit-test link seam. Pin their radio-backed presentation wiring; label
    # behavior itself is covered by fm_tone_presentation_test above.
    add_test(NAME fm_tone_presentation_contract
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tests/fm_tone_presentation_contract_test.py
                     ${CMAKE_CURRENT_SOURCE_DIR})
    # Argument parsing for the logwatch helper (#4912) — blind rest[0]/rest[1]
    # indexing turned a typo into an IndexError traceback.
    add_test(NAME automation_logwatch_arguments
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_automation_logwatch.py)
    add_test(NAME audit_a11y_tree_test
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_audit_a11y_tree.py)
    # Bridge docs must stay in sync with the verb registry (#4174 Phase 3):
    # fail CI if the generated verb table drifts or a detail heading is dup'd.
    add_test(NAME bridge_docs_check
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_bridge_docs.py --check)
    # The Generated Reference pages read names out of C++ string tables;
    # literal() must read a translation-marked entry as its text.
    add_test(NAME gen_reference_literal_test
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_gen_reference_literal.py)
    # The generated seam-probe table (tests/SeamSignalProbeTable.inc) vs
    # IRadioBackend.h. static-checks.yml runs the same --check on every PR;
    # this is the local copy, so `ctest` says so before a push does.
    add_test(NAME seam_probe_table_check
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_seam_probe_table.py --check)
    # The scanner behind that table: access labels end the signals section, so
    # IRadioBackend's protected/private publishLegacyAudio and warnAudioDropped
    # stay out of it.
    add_test(NAME seam_probe_table_scanner
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_gen_seam_probe_table.py)
    # tools/check_wdsp_test_links.py, the Static checks gate that keeps tests
    # off WDSP's C API (#6283): include cycles, transitive headers, the
    # aether_wdsp link rule and its allowlist, on synthetic trees.
    add_test(NAME wdsp_test_links_checker
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_check_wdsp_test_links.py)
    # tools/check_wdsp_patch_twins.py: AetherSDR WDSP patch 28's
    # object-scoped setters still match their SetTXA* twins.
    add_test(NAME wdsp_patch_twins_check
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_wdsp_patch_twins.py)
    # tools/check_shared_core_flags.py, the gate that keeps static and
    # AETHER_SHARED_CORE compile flags equal, on synthetic build directories.
    if(NOT WIN32)
        add_test(NAME shared_core_flags_checker
                 COMMAND ${PYTHON3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_check_shared_core_flags.py)
    endif()
    # tools/hl2/spectrum.py draws a signal on the side of the tuned frequency
    # it is on (#4265). Runs the probe's real capture() with the socket replaced
    # by an object that returns EP6 packets built in the test: nothing is bound,
    # no radio. Stdlib only, so every check in it always runs, and none of
    # them depends on how fast it runs: capture() is handed its clock.
    add_test(NAME hl2_probe_spectrum_handedness
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_hl2_spectrum_handedness.py)
    # The one check that needs numpy: the row panadapter() prints. Its own
    # registration, so a runner without numpy shows it as Skipped (exit 77)
    # and not as a pass that never drew the axis.
    add_test(NAME hl2_probe_spectrum_panadapter
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_hl2_spectrum_handedness.py
                     --panadapter)
    set_tests_properties(hl2_probe_spectrum_panadapter PROPERTIES SKIP_RETURN_CODE 77)
endif()

# Read-only external-device diagnostic registry and provider dispatch. The
# platform-specific Ulanzi HID snapshot is supplied by MainWindow on macOS;
# this test pins the bridge contract without requiring physical hardware.
# Direct handleLine injection; no sockets are opened and no radio is constructed.
add_executable(automation_cell_test tests/automation_cell_test.cpp)
target_include_directories(automation_cell_test PRIVATE src)
target_link_libraries(automation_cell_test PRIVATE aethercore Qt6::Widgets)
add_test(NAME automation_cell_test COMMAND automation_cell_test)
set_tests_properties(automation_cell_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# #5804: `ping` reports the build identity the aether_build_identity target
# generates. Socket-free handleLine injection; no listener, no radio.
add_executable(automation_ping_build_identity_test
    tests/automation_ping_build_identity_test.cpp)
target_include_directories(automation_ping_build_identity_test PRIVATE
    src tests "${AETHER_BUILD_ID_DIR}")
add_dependencies(automation_ping_build_identity_test aether_build_identity)
target_link_libraries(automation_ping_build_identity_test PRIVATE aethercore Qt6::Core)
add_test(NAME automation_ping_build_identity_test
         COMMAND automation_ping_build_identity_test)
# #5804: the capture script itself, driven against a scratch git repository --
# no tag, on a tag, past a tag without re-configuring, dirty, and unchanged
# HEAD leaving the header untouched.
add_test(NAME build_identity_capture_test
         COMMAND ${CMAKE_COMMAND}
                 -DAETHER_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}
                 -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/build_identity_capture_test
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/build_identity_capture_test.cmake)

# Socket-free pointer verbs through handleLine: double-click and click event
# sequences, JSON x/y folding, dragAt fidelity, parented-window de-duplication
# in dumpTree/floors, the authenticated positional `args` form, and the slice
# overlay `get flags` reports. AETHER_SOURCE_DIR because SpectrumWidget links into
# no default-lane test, so its method declaration is pinned as text.
add_executable(automation_boundary_widgets_test tests/automation_boundary_widgets_test.cpp)
target_include_directories(automation_boundary_widgets_test PRIVATE src tests)
target_compile_definitions(automation_boundary_widgets_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(automation_boundary_widgets_test PRIVATE aethercore Qt6::Widgets)
add_test(NAME automation_boundary_widgets_test COMMAND automation_boundary_widgets_test)
set_tests_properties(automation_boundary_widgets_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(automation_menu_lookup_test tests/automation_menu_lookup_test.cpp)
target_include_directories(automation_menu_lookup_test PRIVATE src tests)
target_link_libraries(automation_menu_lookup_test PRIVATE aethercore Qt6::Widgets)
add_test(NAME automation_menu_lookup_test COMMAND automation_menu_lookup_test)
set_tests_properties(automation_menu_lookup_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(automation_gauge_verb_test
    tests/automation_gauge_verb_test.cpp
    # HGauge.h's hover popup is header-inline and calls into this.
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
)
target_include_directories(automation_gauge_verb_test PRIVATE src)
target_link_libraries(automation_gauge_verb_test PRIVATE aethercore Qt6::Widgets)
add_test(NAME automation_gauge_verb_test COMMAND automation_gauge_verb_test)
set_tests_properties(automation_gauge_verb_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Socket-free Stick Pro framing/session injection: no HID access or firmware peer.
add_executable(rigexpert_usb_poc_test tests/rigexpert_usb_poc_test.cpp)
target_include_directories(rigexpert_usb_poc_test PRIVATE src)
target_link_libraries(rigexpert_usb_poc_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME rigexpert_usb_poc_test COMMAND rigexpert_usb_poc_test)

# Socket-free quick-check view over injected reports; no HID access or firmware peer.
add_executable(aetherlab_window_test
    tests/aetherlab_window_test.cpp
    src/gui/AetherLabWidget.cpp
    src/gui/CanonSurface.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
)
target_include_directories(aetherlab_window_test PRIVATE src)
target_link_libraries(aetherlab_window_test PRIVATE aethercore Qt6::Widgets Qt6::Test)
add_test(NAME aetherlab_window_test COMMAND aetherlab_window_test)
set_tests_properties(aetherlab_window_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Socket-free bridge RF/observe-only guards; inject a model provider and button.
add_executable(automation_lab_test tests/automation_lab_test.cpp)
target_include_directories(automation_lab_test PRIVATE src)
target_link_libraries(automation_lab_test PRIVATE aethercore Qt6::Widgets Qt6::Test)
add_test(NAME automation_lab_test COMMAND automation_lab_test)
set_tests_properties(automation_lab_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
# `get tracedebug <pan> bins` at the bridge (#5806): refusals and the meta-call name.
add_executable(automation_tracedebug_bins_test
    tests/automation_tracedebug_bins_test.cpp
)
target_include_directories(automation_tracedebug_bins_test PRIVATE src)
target_compile_definitions(automation_tracedebug_bins_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(automation_tracedebug_bins_test PRIVATE aethercore Qt6::Widgets)
add_test(NAME automation_tracedebug_bins_test COMMAND automation_tracedebug_bins_test)
set_tests_properties(automation_tracedebug_bins_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
# `get panstats` selector/property validation and model discovery (#3960):
# meta-object pans, no QLocalServer listener, no radio and no sockets.
add_executable(automation_panstats_test tests/automation_panstats_test.cpp)
target_include_directories(automation_panstats_test PRIVATE src)
target_link_libraries(automation_panstats_test PRIVATE aethercore Qt6::Widgets)
add_test(NAME automation_panstats_test COMMAND automation_panstats_test)
set_tests_properties(automation_panstats_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
# `get tracedebug <pan> bins` across Receive Sync on/off, pan and zoom (#6720):
# real ReceivePresentationSync, queue, FrameCapture and bridge; no socket.
add_executable(tracedebug_bins_held_frame_scenario_test
    tests/tracedebug_bins_held_frame_scenario_test.cpp
)
target_include_directories(tracedebug_bins_held_frame_scenario_test PRIVATE src)
target_link_libraries(tracedebug_bins_held_frame_scenario_test PRIVATE aethercore Qt6::Widgets)
add_test(NAME tracedebug_bins_held_frame_scenario_test COMMAND tracedebug_bins_held_frame_scenario_test)
set_tests_properties(tracedebug_bins_held_frame_scenario_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(automation_device_diagnostics_test
    tests/automation_device_diagnostics_test.cpp
)
target_include_directories(automation_device_diagnostics_test PRIVATE src)
target_link_libraries(automation_device_diagnostics_test PRIVATE
    aethercore Qt6::Core Qt6::Network
)
add_test(NAME automation_device_diagnostics_test
         COMMAND automation_device_diagnostics_test)

# `connect ip` family resolution + the `family` field on `connect list` (#4912).
# Pure verb-level test against a fake IConnectionAutomation — no socket, no radio.
add_executable(automation_connect_family_test
    tests/automation_connect_family_test.cpp
)
target_include_directories(automation_connect_family_test PRIVATE src tests)
target_link_libraries(automation_connect_family_test PRIVATE
    aethercore Qt6::Core Qt6::Network
)
add_test(NAME automation_connect_family_test COMMAND automation_connect_family_test)

# Socket-free bridge boundaries through handleLine: JSON id rules, the MHz
# contract, deferred connect failures, FM repeater and transmit verbs, and DEXP
# omission on the in-process sim backend. TX permission only on a transport-less model.
add_executable(automation_boundary_core_test tests/automation_boundary_core_test.cpp)
target_include_directories(automation_boundary_core_test PRIVATE src tests)
target_link_libraries(automation_boundary_core_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME automation_boundary_core_test COMMAND automation_boundary_core_test)

add_executable(gui_client_identity_policy_test
    tests/gui_client_identity_policy_test.cpp
)
target_include_directories(gui_client_identity_policy_test PRIVATE src)
target_link_libraries(gui_client_identity_policy_test PRIVATE Qt6::Core)
add_test(NAME gui_client_identity_policy_test COMMAND gui_client_identity_policy_test)

add_executable(gui_client_registration_state_test
    tests/gui_client_registration_state_test.cpp
)
target_include_directories(gui_client_registration_state_test PRIVATE src)
target_link_libraries(gui_client_registration_state_test PRIVATE Qt6::Core)
add_test(NAME gui_client_registration_state_test COMMAND gui_client_registration_state_test)

add_executable(gui_client_registration_recovery_test
    tests/gui_client_registration_recovery_test.cpp
)
target_include_directories(gui_client_registration_recovery_test PRIVATE src tests)
target_link_libraries(gui_client_registration_recovery_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Test
)
add_test(NAME gui_client_registration_recovery_test
         COMMAND gui_client_registration_recovery_test)

add_executable(profile_load_command_test
    tests/profile_load_command_test.cpp
)
target_include_directories(profile_load_command_test PRIVATE src)
target_link_libraries(profile_load_command_test PRIVATE Qt6::Core)
add_test(NAME profile_load_command_test COMMAND profile_load_command_test)

# #3212 — slice recreate policy (reuse restored pan vs create new; slice freq)
add_executable(slice_recreate_policy_test
    tests/slice_recreate_policy_test.cpp
)
target_include_directories(slice_recreate_policy_test PRIVATE src)
target_link_libraries(slice_recreate_policy_test PRIVATE Qt6::Core)
add_test(NAME slice_recreate_policy_test COMMAND slice_recreate_policy_test)

# #3856 — radio-side display inventory policy (Layer B leak classification)
add_executable(display_inventory_policy_test
    tests/display_inventory_policy_test.cpp
)
target_include_directories(display_inventory_policy_test PRIVATE src)
target_link_libraries(display_inventory_policy_test PRIVATE Qt6::Core)
add_test(NAME display_inventory_policy_test COMMAND display_inventory_policy_test)

# QRZ callsign lookup — spotter stream detection, callsign regex,
# CallsignInfo JSON round-trip, 7-day cache TTL rule, and the QRZ XML
# response parser (QrzClient.cpp needs Qt6::Network for QNetworkReply).
add_executable(qrz_callsign_test
    tests/qrz_callsign_test.cpp
    src/core/CwCallsignSpotter.cpp
    src/core/CallsignInfo.cpp
    src/core/CtyDatParser.cpp
    src/core/QrzClient.cpp
    $<TARGET_OBJECTS:aether_test_network_diagnostics>
    # LogManager provides lcQrz (spotter's qCDebug category); it drags
    # AsyncLogWriter + AppSettings for its writer/ctor chain at link time.
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(qrz_callsign_test PRIVATE src)
target_link_libraries(qrz_callsign_test PRIVATE Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME qrz_callsign_test COMMAND qrz_callsign_test)

# #4411: AdifParser::extractField's length guard must not overflow int on a
# crafted <FIELD:len> token. Socket-free; real files through parseFile().
add_executable(adif_parser_test
    tests/adif_parser_test.cpp
    src/core/AdifParser.cpp
    src/core/CtyDatParser.cpp
)
target_include_directories(adif_parser_test PRIVATE src)
target_link_libraries(adif_parser_test PRIVATE Qt6::Core)
add_test(NAME adif_parser_test COMMAND adif_parser_test)

# #8064: callsign -> DXCC entity lookups follow cty.dat's rules, against the
# bundled resources/cty.dat, and the spot worked-status built on them.
add_executable(cty_dat_parser_test tests/cty_dat_parser_test.cpp)
target_include_directories(cty_dat_parser_test PRIVATE src)
target_compile_definitions(cty_dat_parser_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(cty_dat_parser_test PRIVATE aethercore Qt6::Core)
add_test(NAME cty_dat_parser_test COMMAND cty_dat_parser_test)

# RFC #8044: what a log has worked before, and the ADIF fields that takes.
add_executable(worked_before_test tests/worked_before_test.cpp)
target_include_directories(worked_before_test PRIVATE src)
target_compile_definitions(worked_before_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(worked_before_test PRIVATE aethercore Qt6::Core)
add_test(NAME worked_before_test COMMAND worked_before_test)

# FT8/FT4 settings document (Ft8ToolConfig): unknown keys, other sets and a newer schema survive a save.
# Pure JSON, no AppSettings.
add_executable(ft8_config_test tests/ft8_config_test.cpp)
target_include_directories(ft8_config_test PRIVATE src)
target_link_libraries(ft8_config_test PRIVATE aethercore Qt6::Core)
add_test(NAME ft8_config_test COMMAND ft8_config_test)

# FT8/FT4 saving (Ft8Saver): ALL.TXT is appended to, and the 30-day cleanup removes only our .wav files. In a temp dir.
add_executable(ft8_saver_test tests/ft8_saver_test.cpp)
target_include_directories(ft8_saver_test PRIVATE src)
target_link_libraries(ft8_saver_test PRIVATE aethercore Qt6::Core)
add_test(NAME ft8_saver_test COMMAND ft8_saver_test)

# The control words jt9 is driven by, WSJT-X 3.0's and 3.2's. Pure header.
add_executable(ft8_jt9_ipc_test tests/ft8_jt9_ipc_test.cpp)
target_include_directories(ft8_jt9_ipc_test PRIVATE src)
target_link_libraries(ft8_jt9_ipc_test PRIVATE Qt6::Core)
add_test(NAME ft8_jt9_ipc_test COMMAND ft8_jt9_ipc_test)

# FT8/FT4 window: it decodes while it is open, also across the switch to the globe, and only then.
add_executable(ft8_window_test
    tests/ft8_window_test.cpp
    src/gui/Ft8Window.cpp
    src/gui/Ft8InputMeter.cpp
    src/gui/Ft8WaterfallWidget.cpp
    src/gui/Ft8ConfigDialog.cpp
    src/gui/map/MapProviderNetworkAccessManager.cpp
    src/gui/map/CityLightsItem.cpp
    src/gui/map/CityLightsSource.cpp
    src/gui/map/OperaRadarNetwork.cpp
    src/gui/map/LibreRadarNetwork.cpp
    src/gui/map/RegionalRadarComposite.cpp
    src/gui/map/WeatherRadarController.cpp
    src/gui/map/WeatherRadarLegend.cpp
    src/gui/map/MapDisplayWidget.cpp src/gui/map/MapView.cpp src/gui/map/GlobeMapView.cpp
    src/gui/map/MapMarkerBatchItem.cpp src/gui/map/MapMarkerItem.cpp
    src/gui/map/MapPathBatchItem.cpp src/gui/map/MapTerminatorItem.cpp
    src/gui/map/PathForecastPathItem.cpp src/gui/map/PathForecastRoute.cpp
    src/gui/map/WeatherRadarSource.cpp src/gui/map/WeatherRadarTileLayer.cpp
    src/gui/map/WeatherRadarPlaybackItem.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(ft8_window_test PRIVATE src tests)
target_link_libraries(ft8_window_test PRIVATE aetherdesktop_support qgeoview
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Concurrent Qt6::Test Qt6::OpenGL Qt6::OpenGLWidgets)
target_compile_definitions(ft8_window_test PRIVATE AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
if(AETHER_GPU_SPECTRUM)   # the map as the app has it: on macOS its first globe makes the native window anew
    target_compile_definitions(ft8_window_test PRIVATE AETHER_GPU_SPECTRUM)
endif()
set_target_properties(ft8_window_test PROPERTIES AUTOMOC ON)
add_test(NAME ft8_window_test COMMAND ft8_window_test)
set_tests_properties(ft8_window_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 120)

# The FT8/FT4 window on given decodes, for tools/ft8-wsjtx-compare (see its README). Not in the default build.
add_executable(ft8_window_driver EXCLUDE_FROM_ALL
    tools/ft8-wsjtx-compare/ft8_window_driver.cpp
    src/gui/Ft8Window.cpp
    src/gui/Ft8InputMeter.cpp
    src/gui/Ft8WaterfallWidget.cpp
    src/gui/Ft8ConfigDialog.cpp
    src/gui/map/MapProviderNetworkAccessManager.cpp
    src/gui/map/CityLightsItem.cpp
    src/gui/map/CityLightsSource.cpp
    src/gui/map/OperaRadarNetwork.cpp
    src/gui/map/LibreRadarNetwork.cpp
    src/gui/map/RegionalRadarComposite.cpp
    src/gui/map/WeatherRadarController.cpp
    src/gui/map/WeatherRadarLegend.cpp
    src/gui/map/MapDisplayWidget.cpp src/gui/map/MapView.cpp src/gui/map/GlobeMapView.cpp
    src/gui/map/MapMarkerBatchItem.cpp src/gui/map/MapMarkerItem.cpp
    src/gui/map/MapPathBatchItem.cpp src/gui/map/MapTerminatorItem.cpp
    src/gui/map/PathForecastPathItem.cpp src/gui/map/PathForecastRoute.cpp
    src/gui/map/WeatherRadarSource.cpp src/gui/map/WeatherRadarTileLayer.cpp
    src/gui/map/WeatherRadarPlaybackItem.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(ft8_window_driver PRIVATE src tests)
target_link_libraries(ft8_window_driver PRIVATE aetherdesktop_support qgeoview
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Concurrent Qt6::OpenGL Qt6::OpenGLWidgets)
set_target_properties(ft8_window_driver PROPERTIES AUTOMOC ON)

# FT8/FT4 receive model and decoder: slots with a stand-in decoder, the accepted jt9 releases, a crashed run's cleanup,
# and, with an installed WSJT-X of a supported release, two decoders side by side. Exit 77 (skipped) without one.
add_executable(ft8_receive_model_test tests/ft8_receive_model_test.cpp)
target_include_directories(ft8_receive_model_test PRIVATE src tests)
target_link_libraries(ft8_receive_model_test PRIVATE aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
target_compile_definitions(ft8_receive_model_test PRIVATE AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME ft8_receive_model_test COMMAND ft8_receive_model_test)
set_tests_properties(ft8_receive_model_test PROPERTIES SKIP_RETURN_CODE 77
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 300)

# Recorded slots through the FT8 live receive path in real time, to compare WSJT-X releases
# (tools/ft8-parity). Not a test and not in the default build.
add_executable(ft8_live_decode EXCLUDE_FROM_ALL tools/ft8-parity/ft8_live_decode.cpp)
target_include_directories(ft8_live_decode PRIVATE src tests)
target_link_libraries(ft8_live_decode PRIVATE aethercore Qt6::Core Qt6::Gui Qt6::Widgets)

add_executable(shortcut_manager_test
    tests/shortcut_manager_test.cpp
    $<TARGET_OBJECTS:aether_test_shortcut_manager>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(shortcut_manager_test PRIVATE src)
target_link_libraries(shortcut_manager_test PRIVATE Qt6::Core Qt6::Widgets)
add_test(NAME shortcut_manager_test COMMAND shortcut_manager_test)

# One action declaration published to keyboard and MIDI (ControlActionRegistry).
# Socket-free: no radio, no MIDI device, no settings file.
add_executable(control_action_registry_test
    tests/control_action_registry_test.cpp
    src/gui/ControlActionRegistry.cpp
    $<TARGET_OBJECTS:aether_test_shortcut_manager>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(control_action_registry_test PRIVATE src)
target_link_libraries(control_action_registry_test PRIVATE Qt6::Core Qt6::Widgets Qt6::Test)
add_test(NAME control_action_registry_test COMMAND control_action_registry_test)

# A control names its bound key in its tooltip, read from the registry (#5484).
# Socket-free: no radio, no transmitter; settings in a temporary profile.
add_executable(shortcut_tooltip_test
    tests/shortcut_tooltip_test.cpp
    src/gui/ShortcutTooltips.cpp
    src/gui/ControlActionRegistry.cpp
    $<TARGET_OBJECTS:aether_test_shortcut_manager>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(shortcut_tooltip_test PRIVATE src tests)
target_link_libraries(shortcut_tooltip_test PRIVATE Qt6::Widgets Qt6::Test)
add_test(NAME shortcut_tooltip_test COMMAND shortcut_tooltip_test)
set_tests_properties(shortcut_tooltip_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Actual Qt key delivery, socket-free; no radio or transmitter is constructed.
add_executable(window_shortcut_test
    tests/window_shortcut_test.cpp
    $<TARGET_OBJECTS:aether_test_shortcut_manager>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(window_shortcut_test PRIVATE src)
target_link_libraries(window_shortcut_test PRIVATE Qt6::Widgets Qt6::Test)
add_test(NAME window_shortcut_test COMMAND window_shortcut_test)
set_tests_properties(window_shortcut_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(antenna_alias_test
    tests/antenna_alias_test.cpp
)
target_include_directories(antenna_alias_test PRIVATE src)
target_link_libraries(antenna_alias_test PRIVATE aethercore Qt6::Core)
set_target_properties(antenna_alias_test PROPERTIES AUTOMOC ON)
add_test(NAME antenna_alias_test COMMAND antenna_alias_test)

add_executable(mqtt_antenna_alias_test
    tests/mqtt_antenna_alias_test.cpp
    src/core/MqttAntennaAlias.cpp
)
target_include_directories(mqtt_antenna_alias_test PRIVATE src)
target_link_libraries(mqtt_antenna_alias_test PRIVATE Qt6::Core)
add_test(NAME mqtt_antenna_alias_test COMMAND mqtt_antenna_alias_test)

# Terrain analysis: the engine against independent solutions, and .PRO reading.
add_executable(terrain_analysis_test
    tests/terrain_analysis_test.cpp
    src/core/terrain/TerrainAnalysis.cpp
    src/core/terrain/TerrainAntennaFile.cpp
    src/core/terrain/TerrainAntennaModel.cpp
    src/core/terrain/TerrainFullWave.cpp
    src/core/terrain/TerrainProfileFile.cpp
    src/core/terrain/TerrainWireAntennas.cpp
    src/core/terrain/TerrainWireSolver.cpp
)
target_include_directories(terrain_analysis_test PRIVATE src)
target_link_libraries(terrain_analysis_test PRIVATE Qt6::Core aether_necpp)
add_test(NAME terrain_analysis_test COMMAND terrain_analysis_test)

# Terrain elevation downloads are opt-in and do not give away the position.
add_executable(terrain_elevation_source_test tests/terrain_elevation_source_test.cpp)
target_include_directories(terrain_elevation_source_test PRIVATE src tests)
target_link_libraries(terrain_elevation_source_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Network)
add_test(NAME terrain_elevation_source_test COMMAND terrain_elevation_source_test)
set_tests_properties(terrain_elevation_source_test PROPERTIES TIMEOUT 30)

# Green Heron Everyware antenna switch. The protocol test is pure — verbatim
# wire fixtures in, records out, no socket — which is why GreenHeronProtocol.cpp
# has no I/O in it.
add_executable(green_heron_protocol_test
    tests/green_heron_protocol_test.cpp
    src/core/GreenHeronProtocol.cpp
)
target_include_directories(green_heron_protocol_test PRIVATE src)
target_link_libraries(green_heron_protocol_test PRIVATE Qt6::Core)
add_test(NAME green_heron_protocol_test COMMAND green_heron_protocol_test)

# microHAM TRIO antenna switch, which AetherSDR never switches. Pure: recorded state documents in,
# snapshots and session decisions out, no socket and no clock.
add_executable(microham_trio_protocol_test
    tests/microham_trio_protocol_test.cpp
    src/core/MicrohamTrioProtocol.cpp
)
target_include_directories(microham_trio_protocol_test PRIVATE src)
target_link_libraries(microham_trio_protocol_test PRIVATE Qt6::Core)
add_test(NAME microham_trio_protocol_test COMMAND microham_trio_protocol_test)

# The held session over an injected transport and clock: handshake bytes,
# framing, keep-alive, an eviction that is never retaken, release, close.
add_executable(microham_trio_session_test
    tests/microham_trio_session_test.cpp
    src/core/MicrohamTrioSession.cpp
    src/core/MicrohamTrioWebSocket.cpp
    src/core/MicrohamTrioProtocol.cpp
)
target_include_directories(microham_trio_session_test PRIVATE src)
target_link_libraries(microham_trio_session_test PRIVATE Qt6::Core)
set_target_properties(microham_trio_session_test PROPERTIES AUTOMOC ON)
add_test(NAME microham_trio_session_test COMMAND microham_trio_session_test)

# The TRIO model on a scripted transport and a hand-moved clock: settings,
# session words, eviction, release, failures, a cancelled Test; nothing but
# the handshake, keep-alives and a close leaves. Binds no socket; the
# settings store is a private temporary profile.
add_executable(microham_trio_model_test tests/microham_trio_model_test.cpp)
target_include_directories(microham_trio_model_test PRIVATE src tests)
target_link_libraries(microham_trio_model_test PRIVATE aethercore Qt6::Core)
add_test(NAME microham_trio_model_test COMMAND microham_trio_model_test)

# The Trio row on the Peripherals page with a scripted Trio: Add, Connect,
# DIRECT / OFFLINE / Needs attention, the state field, Web UI, Remove.
add_executable(microham_trio_peripherals_test
    tests/microham_trio_peripherals_test.cpp
    tests/fakes/PeripheralAuthStoreFake.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    src/gui/RadioSetupDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    src/gui/RtlReceiverSettingsWidget.cpp
    src/gui/NtpSourcesPage.cpp
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    src/gui/ControlAvailabilityRegistry.cpp
    src/gui/RadioSetupDialog_Peripherals.cpp
    src/gui/PassiveAmpSettingsWidget.cpp
    src/gui/AntennaGeniusSetupDialog.cpp
    src/gui/TunerGeniusSetupDialog.cpp
    src/gui/PowerGeniusSetupDialog.cpp
    src/gui/Kxpa100AdvancedWidget.cpp
    src/gui/Kat500AdvancedWidget.cpp
    src/gui/Kpa500AdvancedWidget.cpp
    src/gui/AntennaGeniusApplet.cpp
    src/gui/ShackSwitchApplet.cpp
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    src/gui/KiwiPublicReceiverPicker.cpp
    src/gui/GuardedSlider.h)
target_include_directories(microham_trio_peripherals_test PRIVATE tests/fakes src tests)
target_link_libraries(microham_trio_peripherals_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
set_target_properties(microham_trio_peripherals_test PROPERTIES AUTOMOC ON)
add_test(NAME microham_trio_peripherals_test COMMAND microham_trio_peripherals_test)
set_tests_properties(microham_trio_peripherals_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# The Trio's ports as a station device of a socket-free radio: RadioModel's
# registry, the view the antenna menus get, the commands a pick sends, every
# refusal, above all while keyed or in the backend's transmit tail.
add_executable(microham_trio_link_test tests/microham_trio_link_test.cpp)
target_include_directories(microham_trio_link_test PRIVATE src tests)
target_link_libraries(microham_trio_link_test PRIVATE aethercore Qt6::Core)
add_test(NAME microham_trio_link_test COMMAND microham_trio_link_test)

# Station antenna switches in the RX ANT / TX ANT menus and fields: one
# submenu per device (src/gui/StationAntennaMenu.h), the shared refusal
# sentences. Hand-made views on a real RadioModel.
add_executable(station_antenna_menu_test tests/station_antenna_menu_test.cpp)
target_include_directories(station_antenna_menu_test PRIVATE src src/gui tests)
target_link_libraries(station_antenna_menu_test PRIVATE aethercore Qt6::Widgets)
add_test(NAME station_antenna_menu_test COMMAND station_antenna_menu_test)
set_tests_properties(station_antenna_menu_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The panadapter's RX ANT combo with a station switch: a refresh skipped under
# the open list is replayed when it closes, and a station pick does not rebuild
# the combo inside its own index signal. Widget only, offscreen, no socket.
add_executable(spectrum_overlay_station_antenna_test
    tests/spectrum_overlay_station_antenna_test.cpp
    $<TARGET_OBJECTS:aether_test_spectrum_overlay_menu>
    src/gui/FrontEndOverloadIndicator.cpp
    $<TARGET_OBJECTS:aether_test_spectrum_overlay_wheel_guard>
    $<TARGET_OBJECTS:aether_test_memory_browse_panel>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_dsp_param_popup>
)
target_include_directories(spectrum_overlay_station_antenna_test PRIVATE src)
if(DEBIAN_GPU_FIX_REQUIRED)
    target_include_directories(spectrum_overlay_station_antenna_test PRIVATE
        "${DEBIAN_PRIVATE_INC}"
        "${DEBIAN_PRIVATE_INC}/QtGui"
    )
endif()
if(QT_FRAMEWORK_PRIVATE_INC)
    target_include_directories(spectrum_overlay_station_antenna_test PRIVATE
        "${QT_FRAMEWORK_PRIVATE_INC}"
        "${QT_FRAMEWORK_PRIVATE_INC}/QtGui"
    )
endif()
target_link_libraries(spectrum_overlay_station_antenna_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test
)
if(TARGET Qt6::GuiPrivate)
    target_link_libraries(spectrum_overlay_station_antenna_test PRIVATE Qt6::GuiPrivate)
endif()
set_target_properties(spectrum_overlay_station_antenna_test PROPERTIES AUTOMOC ON)
add_test(NAME spectrum_overlay_station_antenna_test
         COMMAND spectrum_overlay_station_antenna_test)
set_tests_properties(spectrum_overlay_station_antenna_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# aethersdr/radio/state payload shape + the drive-publish timing contract
# (#5518). Links the real TransmitModel because the have-status latch and the
# coalesce debounce are half the contract; MqttRadioState.cpp itself is pure.
add_executable(mqtt_radio_state_test
    tests/mqtt_radio_state_test.cpp
    src/core/MqttRadioState.cpp
    src/models/TransmitModel.cpp
    src/core/ClientQuindarTone.cpp
    src/core/TxOffDelaySettings.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_log_manager>
)
target_include_directories(mqtt_radio_state_test PRIVATE src)
target_link_libraries(mqtt_radio_state_test PRIVATE Qt6::Core)
if(UNIX)
    target_link_libraries(mqtt_radio_state_test PRIVATE pthread)
endif()
add_test(NAME mqtt_radio_state_test COMMAND mqtt_radio_state_test)

add_executable(mqtt_settings_test
    tests/mqtt_settings_test.cpp
    src/core/MqttSettings.cpp
    src/core/MqttAntennaAlias.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(mqtt_settings_test PRIVATE src)
target_link_libraries(mqtt_settings_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME mqtt_settings_test COMMAND mqtt_settings_test)

# Pure-math test for the ATU pre-tune center-frequency calculator.
# Locks in the IARU R1 reference table from issue #2624 so future edits
# to computeCenters() can't silently regress the per-band point counts.
add_executable(atu_pretune_centers_test
    tests/atu_pretune_centers_test.cpp
)
target_include_directories(atu_pretune_centers_test PRIVATE src)
target_link_libraries(atu_pretune_centers_test PRIVATE Qt6::Core)
add_test(NAME atu_pretune_centers_test COMMAND atu_pretune_centers_test)

add_executable(cw_sidetone_test
    tests/cw_sidetone_test.cpp
    src/core/CwSidetoneGenerator.cpp
)
target_include_directories(cw_sidetone_test PRIVATE src)
target_link_libraries(cw_sidetone_test PRIVATE Qt6::Core)
add_test(NAME cw_sidetone_test COMMAND cw_sidetone_test)

# #5713 — WHICH sidetone backend gets constructed, before the #4978 policy
# below decides what it is handed. Pure, header-only, so the platform/build/
# preference truth table is a compile-time assertion. The row that matters is
# "Windows + PortAudio built + nothing saved -> QAudioSink": shipping PortAudio
# in the Windows installer (#5200/#5201) flipped that default with no line of
# code saying so, and v26.9.3 heap-corrupted at connect on three field boxes.
add_executable(cw_sidetone_backend_policy_test
    tests/cw_sidetone_backend_policy_test.cpp
)
target_include_directories(cw_sidetone_backend_policy_test PRIVATE src)
add_test(NAME cw_sidetone_backend_policy_test COMMAND cw_sidetone_backend_policy_test)

# #4978 — which device the CW sidetone backend is handed at start(). Pure,
# header-only policy, so the whole truth table is a compile-time assertion; the
# "saved device that IS the system default still takes the name-match path" row
# pins the documented reach of the fix.
add_executable(cw_sidetone_start_policy_test
    tests/cw_sidetone_start_policy_test.cpp
)
target_include_directories(cw_sidetone_start_policy_test PRIVATE src)
add_test(NAME cw_sidetone_start_policy_test COMMAND cw_sidetone_start_policy_test)

# The explicit-selection name rule (#5123): pure QString predicate, no
# PortAudio, so the captured Linux/Windows device names are checked on every
# runner regardless of which audio backends it has.
add_executable(cw_sidetone_device_match_test tests/cw_sidetone_device_match_test.cpp)
target_include_directories(cw_sidetone_device_match_test PRIVATE src)
target_link_libraries(cw_sidetone_device_match_test PRIVATE Qt6::Core)
add_test(NAME cw_sidetone_device_match_test COMMAND cw_sidetone_device_match_test)

# The env-gated sample-exact edge probe both sidetone sinks feed (#5200). No
# PortAudio and no audio device: scan() takes a plain interleaved float
# buffer, so the instrument is a pure function of its samples and runs on every
# runner. The load-bearing row is the empty-stream reset — dump() used to skip
# its reset when a stream recorded no edges, leaking that stream's whole sample
# count into the next one, which silently displaced every position the probe
# reported afterwards.
add_executable(cw_sidetone_edge_probe_test tests/cw_sidetone_edge_probe_test.cpp)
target_include_directories(cw_sidetone_edge_probe_test PRIVATE src)
target_link_libraries(cw_sidetone_edge_probe_test PRIVATE Qt6::Core)
add_test(NAME cw_sidetone_edge_probe_test COMMAND cw_sidetone_edge_probe_test)

# The PCM layouts the local playback sinks write on a mono-only output (#7618):
# the (L+R)/2 folds, the WAV player's mono-to-sink layout, and the sidetone's
# Int16 render, whose reused scratch must not replay the last block while idle.
# Header-only and device-free.
add_executable(local_playback_pcm_test tests/local_playback_pcm_test.cpp)
target_include_directories(local_playback_pcm_test PRIVATE src)
target_link_libraries(local_playback_pcm_test PRIVATE Qt6::Core)
add_test(NAME local_playback_pcm_test COMMAND local_playback_pcm_test)

# The WFM output tries one real start in its 48 kHz Float layout and refuses the
# output when that fails, instead of opening another format. The sink start is
# injected (WaveOutWriterTestAccess), so no audio server is reached.
add_executable(wave_out_writer_test tests/wave_out_writer_test.cpp)
target_include_directories(wave_out_writer_test PRIVATE src)
target_link_libraries(wave_out_writer_test PRIVATE aethercore Qt6::Core Qt6::Multimedia)
add_test(NAME wave_out_writer_test COMMAND wave_out_writer_test)

# #4281 — who owns the Client-Side QSO recorder's TX slot. Pure, header-only,
# so the truth table is a compile-time assertion; the run-time rows carry the
# labels. The static_assert on the function's own type is the regression pin:
# the defect was an extra input (mic-capture state), so re-adding one fails the
# build rather than silently restoring room noise over the recorded CW.
add_executable(cw_record_gate_test
    tests/cw_record_gate_test.cpp
)
target_include_directories(cw_record_gate_test PRIVATE src)
add_test(NAME cw_record_gate_test COMMAND cw_record_gate_test)

# #5028 — the RTTY sensitivity slider's confidence mapping. Pure, header-only;
# the floor/default/ceiling rows are compile-time static_asserts, so every CI
# build enforces them even outside the ctest gates.
add_executable(rtty_decoder_sensitivity_test tests/rtty_decoder_sensitivity_test.cpp)
target_include_directories(rtty_decoder_sensitivity_test PRIVATE src)
add_test(NAME rtty_decoder_sensitivity_test COMMAND rtty_decoder_sensitivity_test)

# #5353 — the RTTY decoder's enable flag: dismissing the pane with ✕ must
# outlive the slice/frequency events that used to re-derive its visibility
# from the mode, and must not clobber the sensitivity field it shares an
# object with.
add_executable(rtty_decode_settings_test tests/rtty_decode_settings_test.cpp)
target_include_directories(rtty_decode_settings_test PRIVATE src tests)
target_link_libraries(rtty_decode_settings_test PRIVATE aethercore Qt6::Core)
add_test(NAME rtty_decode_settings_test COMMAND rtty_decode_settings_test)

# RTTY receive-decoder selection (#7680): injected PCM, binds no sockets.
add_executable(rtty_rx_model_test tests/rtty_rx_model_test.cpp)
target_link_libraries(rtty_rx_model_test PRIVATE aethercore Qt6::Core)
add_test(NAME rtty_rx_model_test COMMAND rtty_rx_model_test)
set_tests_properties(rtty_rx_model_test PROPERTIES TIMEOUT 15)

# DeepRTTY port (#7680): CTC, merger, ITA2, config and spectrogram; no model, binds no sockets.
add_executable(deep_rtty_engine_test tests/deep_rtty_engine_test.cpp)
target_link_libraries(deep_rtty_engine_test PRIVATE aethercore Qt6::Core)
add_test(NAME deep_rtty_engine_test COMMAND deep_rtty_engine_test)
set_tests_properties(deep_rtty_engine_test PROPERTIES TIMEOUT 15)

add_executable(cwx_local_keyer_drift_test
    tests/cwx_local_keyer_drift_test.cpp
    src/core/CwxLocalKeyer.cpp
    src/core/CwxLocalKeyer.h
    src/core/ThreadName.cpp
)
target_include_directories(cwx_local_keyer_drift_test PRIVATE src)
target_link_libraries(cwx_local_keyer_drift_test PRIVATE Qt6::Core)
if(UNIX)
    target_link_libraries(cwx_local_keyer_drift_test PRIVATE pthread)
endif()
add_test(NAME cwx_local_keyer_drift_test COMMAND cwx_local_keyer_drift_test)

add_executable(ax25_frame_formatter_test
    tests/ax25_frame_formatter_test.cpp
    src/core/tnc/Ax25FrameFormatter.cpp
)
target_include_directories(ax25_frame_formatter_test PRIVATE src)
target_link_libraries(ax25_frame_formatter_test PRIVATE Qt6::Core)
add_test(NAME ax25_frame_formatter_test COMMAND ax25_frame_formatter_test)

add_executable(ax25_libmodem_shim_test
    tests/ax25_libmodem_shim_test.cpp
    src/core/Resampler.cpp
    src/core/tnc/Ax25AudioCapture.cpp
    src/core/tnc/AetherAx25LibmodemShim.cpp
    src/core/tnc/HdlcCodec.cpp
    src/core/tnc/Ax25FrameFormatter.cpp
    src/core/tnc/Ax25.cpp
    src/core/tnc/KissFraming.cpp
    # LogManager.cpp provides lcAx25 (the shim's qCDebug category, #2763);
    # LogManager.cpp depends on AsyncLogWriter via the m_writer member, so
    # AppSettings + AsyncLogWriter come along to satisfy the constructor /
    # destructor chain at link time.
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(ax25_libmodem_shim_test PRIVATE
    src
    ${CMAKE_SOURCE_DIR}/third_party/r8brain
)
target_link_libraries(ax25_libmodem_shim_test PRIVATE Qt6::Core aether_libmodem_core
    aether_afskdemod)
add_test(NAME ax25_libmodem_shim_test COMMAND ax25_libmodem_shim_test)

add_executable(hdlc_codec_test
    tests/hdlc_codec_test.cpp
    src/core/tnc/HdlcCodec.cpp
)
target_include_directories(hdlc_codec_test PRIVATE src)
target_link_libraries(hdlc_codec_test PRIVATE aether_libmodem_core)
add_test(NAME hdlc_codec_test COMMAND hdlc_codec_test)

# Contour ShuttleXpress / ShuttlePro v2 report decoding (#5927). The parsers
# are pure byte decoders with no hidapi dependency, so the test is built
# unconditionally; HAVE_HIDAPI only unlocks the #ifdef around them.
add_executable(hid_device_parser_test
    tests/hid_device_parser_test.cpp
    src/core/HidDeviceParser.cpp
)
target_include_directories(hid_device_parser_test PRIVATE src)
target_compile_definitions(hid_device_parser_test PRIVATE HAVE_HIDAPI)
add_test(NAME hid_device_parser_test COMMAND hid_device_parser_test)

# Offline AX.25 decode diagnostic: replays a captured WAV through the decoder.
# not registered: offline troubleshooting tool that needs a user-supplied WAV.
add_executable(ax25_replay EXCLUDE_FROM_ALL
    tools/ax25_replay.cpp
    tools/Ax25ReplayWav.cpp
    src/core/tnc/AetherAx25LibmodemShim.cpp
    src/core/tnc/Ax25FrameFormatter.cpp
    src/core/tnc/HdlcCodec.cpp
    src/core/tnc/KissFraming.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(ax25_replay PRIVATE src)
target_link_libraries(ax25_replay PRIVATE Qt6::Core aether_libmodem_core aether_afskdemod)

# File-only parser coverage; no modem, settings, or radio transport.
add_executable(ax25_replay_wav_test
    tests/ax25_replay_wav_test.cpp
    tools/Ax25ReplayWav.cpp
)
target_include_directories(ax25_replay_wav_test PRIVATE tools)
target_link_libraries(ax25_replay_wav_test PRIVATE Qt6::Core Qt6::Test)
add_test(NAME ax25_replay_wav_test COMMAND ax25_replay_wav_test)

# not registered: offline session analyzer that needs a user-supplied capture.
add_executable(ax25_session_analyze EXCLUDE_FROM_ALL
    tools/ax25_session_analyze.cpp
    tools/Ax25SessionWav.cpp
    src/core/tnc/AetherAx25LibmodemShim.cpp
    src/core/tnc/Ax25FrameFormatter.cpp
    src/core/tnc/HdlcCodec.cpp
    src/core/tnc/Ax25.cpp
    src/core/tnc/Ax25Connection.cpp
    src/core/tnc/KissFraming.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(ax25_session_analyze PRIVATE src)
target_link_libraries(ax25_session_analyze PRIVATE Qt6::Core aether_libmodem_core aether_afskdemod)

# File-only parser coverage; no modem, settings, or radio transport.
add_executable(ax25_session_wav_test
    tests/ax25_session_wav_test.cpp
    tools/Ax25SessionWav.cpp
)
target_include_directories(ax25_session_wav_test PRIVATE tools)
target_link_libraries(ax25_session_wav_test PRIVATE Qt6::Core Qt6::Test)
add_test(NAME ax25_session_wav_test COMMAND ax25_session_wav_test)

# AX.25 airtime model + link-liveness behaviour (T3 idle poll, bounded REJ
# recovery, SABME refusal, Karn-safe RTT sampling). See docs/HFMODEM.md.
add_executable(ax25_link_timing_test
    tests/ax25_link_timing_test.cpp
    src/core/tnc/Ax25.cpp
    src/core/tnc/Ax25Connection.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(ax25_link_timing_test PRIVATE src tests)
target_link_libraries(ax25_link_timing_test PRIVATE Qt6::Core)
add_test(NAME ax25_link_timing_test COMMAND ax25_link_timing_test)

# When the modem's queued frames may key, and per-client KISS parameters.
add_executable(csma_gate_test
    tests/csma_gate_test.cpp
    src/core/tnc/KissFraming.cpp
)
target_include_directories(csma_gate_test PRIVATE src)
target_link_libraries(csma_gate_test PRIVATE Qt6::Core)
add_test(NAME csma_gate_test COMMAND csma_gate_test)

add_executable(pms_mailbox_test
    $<TARGET_OBJECTS:aether_test_tx_coordinator>
    tests/pms_mailbox_test.cpp
    src/core/tnc/Ax25.cpp
    src/core/tnc/Ax25Connection.cpp
    src/core/pms/PmsMailbox.cpp
    # Ax25Connection logs link timing / RTT via lcAx25Link; LogManager brings
    # AsyncLogWriter (member) along, same pattern as tnc_terminal_test.
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(pms_mailbox_test PRIVATE src)
target_link_libraries(pms_mailbox_test PRIVATE Qt6::Core)
add_test(NAME pms_mailbox_test COMMAND pms_mailbox_test)

# APRS info-field codec (pure parsing/encoding, no DSP).
add_executable(aprs_packet_test
    tests/aprs_packet_test.cpp
    src/core/aprs/AprsPacket.cpp
    src/core/tnc/Ax25.cpp
)
target_include_directories(aprs_packet_test PRIVATE src)
target_link_libraries(aprs_packet_test PRIVATE Qt6::Core)
add_test(NAME aprs_packet_test COMMAND aprs_packet_test)

# APRS messaging engine + station roster. LogManager.cpp provides lcAx25
# (the qCWarning category used by the persistence paths); it drags in
# AsyncLogWriter + AppSettings, same as ax25_libmodem_shim_test.
add_executable(aprs_messenger_test
    $<TARGET_OBJECTS:aether_test_tx_coordinator>
    tests/aprs_messenger_test.cpp
    src/core/aprs/AprsPacket.cpp
    src/core/aprs/AprsMessenger.cpp
    src/core/aprs/AprsStationList.cpp
    src/core/tnc/Ax25.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(aprs_messenger_test PRIVATE src)
target_link_libraries(aprs_messenger_test PRIVATE Qt6::Core)
add_test(NAME aprs_messenger_test COMMAND aprs_messenger_test)

add_executable(aprs_fill_in_digipeater_test
    tests/aprs_fill_in_digipeater_test.cpp
    src/core/aprs/AprsFillInDigipeater.cpp
    src/core/tnc/Ax25.cpp
)
target_include_directories(aprs_fill_in_digipeater_test PRIVATE src)
target_link_libraries(aprs_fill_in_digipeater_test PRIVATE Qt6::Core)
add_test(NAME aprs_fill_in_digipeater_test COMMAND aprs_fill_in_digipeater_test)

# Socket-free injected APRS frames, producer cancellation and queue admission.
add_executable(aprs_digipeater_model_test
    $<TARGET_OBJECTS:aether_test_tx_coordinator>
    tests/aprs_digipeater_model_test.cpp
    src/models/AprsDigipeaterModel.cpp
    src/core/aprs/AprsFillInDigipeater.cpp
    src/core/aprs/AprsBeacon.cpp
    src/core/aprs/AprsPacket.cpp
    src/core/tnc/Ax25.cpp
)
target_include_directories(aprs_digipeater_model_test PRIVATE src)
target_link_libraries(aprs_digipeater_model_test PRIVATE Qt6::Core)
add_test(NAME aprs_digipeater_model_test COMMAND aprs_digipeater_model_test)

add_executable(tnc_terminal_test
    $<TARGET_OBJECTS:aether_test_tx_coordinator>
    tests/tnc_terminal_test.cpp
    src/core/tnc/Ax25.cpp
    src/core/tnc/Ax25Connection.cpp
    src/core/tnc/HeardList.cpp
    src/core/tnc/AnsiTerminalBuffer.cpp
    src/core/tnc/TncTerminal.cpp
    # HeardList now emits qCWarning(lcAx25) on persistence failure; pull in
    # LogManager + its deps so the category symbol resolves.
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(tnc_terminal_test PRIVATE src)
target_link_libraries(tnc_terminal_test PRIVATE Qt6::Core)
add_test(NAME tnc_terminal_test COMMAND tnc_terminal_test)

add_executable(tnc_terminal_widget_test
    tests/tnc_terminal_widget_test.cpp
    src/gui/TncTerminalWidget.cpp
    src/core/tnc/AnsiTerminalBuffer.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(tnc_terminal_widget_test PRIVATE src tests)
target_link_libraries(tnc_terminal_widget_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
add_test(NAME tnc_terminal_widget_test COMMAND tnc_terminal_widget_test)
set_tests_properties(tnc_terminal_widget_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(ax25_conok_dialog_test
    tests/ax25_conok_dialog_test.cpp
    src/gui/Ax25HfPacketDecodeDialog.cpp
    src/gui/TncTerminalWidget.cpp
    src/gui/AprsRateGraph.cpp
    src/gui/DStarAccessibility.cpp
    src/gui/DStarModemPage.cpp
    src/gui/Data2gMonitorPage.cpp
    src/gui/HfGatewayPage.cpp
    src/gui/AprsMessagesDialog.cpp
    src/gui/AprsSymbolIcons.cpp
    src/gui/CanonPrompt.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(ax25_conok_dialog_test PRIVATE src tests)
# Qt6::Network: the AGWPE cases open loopback listeners on 127.0.0.1:18003 and
# :18004 (QSKIP where they cannot bind).
target_link_libraries(ax25_conok_dialog_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Network Qt6::Widgets Qt6::Test)
set_target_properties(ax25_conok_dialog_test PROPERTIES AUTOMOC ON)
add_test(NAME ax25_conok_dialog_test COMMAND ax25_conok_dialog_test)
set_tests_properties(ax25_conok_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 60)

# AGWPE host interface (Pat / Winlink): a TCP client plays Pat, a bare
# Ax25Connection plays the gateway.
add_executable(agwpe_server_test
    tests/agwpe_server_test.cpp
    src/core/tnc/AgwpeFraming.cpp
    src/core/tnc/AgwpeServer.cpp
    src/core/tnc/Ax25.cpp
    src/core/tnc/Ax25Connection.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(agwpe_server_test PRIVATE src)
target_link_libraries(agwpe_server_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME agwpe_server_test COMMAND agwpe_server_test)
# Opens a TCP listener on 127.0.0.1:18000; exits 77 (skipped) where it cannot bind.
set_tests_properties(agwpe_server_test PROPERTIES SKIP_RETURN_CODE 77)

# #8069: the first transmit on a Flex with no dax_tx stream yet, through the real
# AX.25 window, RX playback and voice keyer. A fake Flex, no radio socket; real
# waits, about 9 s.
add_executable(dax_tx_first_stream_test
    tests/dax_tx_first_stream_test.cpp
    src/gui/Ax25HfPacketDecodeDialog.cpp
    src/gui/RxPlaybackTransmitter.cpp
    src/gui/TncTerminalWidget.cpp
    src/gui/AprsRateGraph.cpp
    src/gui/DStarAccessibility.cpp
    src/gui/DStarModemPage.cpp
    src/gui/Data2gMonitorPage.cpp
    src/gui/HfGatewayPage.cpp
    src/gui/AprsMessagesDialog.cpp
    src/gui/AprsSymbolIcons.cpp
    src/gui/CanonPrompt.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(dax_tx_first_stream_test PRIVATE src tests)
target_link_libraries(dax_tx_first_stream_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Multimedia)
set_target_properties(dax_tx_first_stream_test PROPERTIES AUTOMOC ON)
add_test(NAME dax_tx_first_stream_test COMMAND dax_tx_first_stream_test)
set_tests_properties(dax_tx_first_stream_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 60)

add_executable(cwx_speed_modifier_test
    tests/cwx_speed_modifier_test.cpp
    src/models/CwxModel.cpp
    src/models/CwxModel.h
    # CwxModel now logs via lcCw (qCWarning) — pull in the logging category.
    # LogManager depends on AsyncLogWriter (member) + AppSettings (retention
    # config), so both come along to satisfy the link. (#3949)
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(cwx_speed_modifier_test PRIVATE src)
target_link_libraries(cwx_speed_modifier_test PRIVATE Qt6::Core)
add_test(NAME cwx_speed_modifier_test COMMAND cwx_speed_modifier_test)

# Queue-drain watch state machine: epoch guard, live-char arming, and the
# CwxModel-side invariant the RadioModel flicker-immune release latch relies on. (#3949)
add_executable(cwx_drain_watch_test
    tests/cwx_drain_watch_test.cpp
    src/models/CwxModel.cpp
    src/models/CwxModel.h
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(cwx_drain_watch_test PRIVATE src)
target_link_libraries(cwx_drain_watch_test PRIVATE Qt6::Core Qt6::Test)
add_test(NAME cwx_drain_watch_test COMMAND cwx_drain_watch_test)

# Socket-free CWX command bytes and macro status parsing (FlexLib 4.3.16).
add_executable(cwx_quote_test
    tests/cwx_quote_test.cpp
    src/models/CwxModel.cpp
    src/models/CwxModel.h
    src/core/backends/flex/CommandParser.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(cwx_quote_test PRIVATE src)
target_link_libraries(cwx_quote_test PRIVATE Qt6::Core Qt6::Test)
add_test(NAME cwx_quote_test COMMAND cwx_quote_test)

# Socket-free typed CWX requests, callback ordering and original-batch fences.
add_executable(cwx_control_routing_test tests/cwx_control_routing_test.cpp)
target_include_directories(cwx_control_routing_test PRIVATE src)
target_link_libraries(cwx_control_routing_test PRIVATE aethercore Qt6::Core)
add_test(NAME cwx_control_routing_test COMMAND cwx_control_routing_test)

# hasCwTextKeyer() (#7146 part 1) and the hostCwKeyingControl declarations of
# every real backend; no text-CW surface moved yet. Injected backend, no socket.
add_executable(cw_text_capability_test tests/cw_text_capability_test.cpp)
target_include_directories(cw_text_capability_test PRIVATE src tests)
target_link_libraries(cw_text_capability_test PRIVATE
    aethercore Qt6::Core Qt6::Network)
add_test(NAME cw_text_capability_test COMMAND cw_text_capability_test)

# #7146 part 2: the host CW text engine in RadioModel behind CwxModel: timing,
# per-element gates, the queue between senders, scoped and clear-all stops,
# paddle takeover. Injected backend, no socket, nothing keyed.
add_executable(host_cw_text_engine_test tests/host_cw_text_engine_test.cpp)
target_include_directories(host_cw_text_engine_test PRIVATE src tests)
target_link_libraries(host_cw_text_engine_test PRIVATE
    aethercore Qt6::Core Qt6::Network)
add_test(NAME host_cw_text_engine_test COMMAND host_cw_text_engine_test)

add_executable(cwx_panel_test
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    tests/cwx_panel_test.cpp
    src/gui/CwxPanel.cpp
    src/gui/CwxPanel.h
)
target_include_directories(cwx_panel_test PRIVATE src)
target_link_libraries(cwx_panel_test PRIVATE
    aetherdesktop_support Qt6::Core Qt6::Widgets
)
add_test(NAME cwx_panel_test COMMAND cwx_panel_test)
set_tests_properties(cwx_panel_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# CW decoder pane: the RX/TX separator space (#2417) is inserted as plain text,
# not collapsed away as an HTML whitespace fragment (#7302).
add_executable(cw_decode_text_run_test
    tests/cw_decode_text_run_test.cpp
    src/gui/CwDecodeTextRun.h
)
target_include_directories(cw_decode_text_run_test PRIVATE src)
target_link_libraries(cw_decode_text_run_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
add_test(NAME cw_decode_text_run_test COMMAND cw_decode_text_run_test)
set_tests_properties(cw_decode_text_run_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# DvkModel behind the VoiceKeyer interface (RFC #4214): SmartSDR wire
# text unchanged, radio status reaches listeners through the interface's
# signals, WAV import/export goes out as requests gated by the busy probe.
add_executable(voice_keyer_dvk_model_test
    tests/voice_keyer_dvk_model_test.cpp
    src/models/DvkModel.cpp
    src/models/DvkModel.h
    src/models/VoiceKeyer.cpp
    $<TARGET_OBJECTS:aether_test_tx_coordinator>
    src/models/VoiceKeyer.h
    src/core/backends/flex/FlexTransmitServiceStatus.cpp
)
target_include_directories(voice_keyer_dvk_model_test PRIVATE src tests)
target_link_libraries(voice_keyer_dvk_model_test PRIVATE Qt6::Core)
add_test(NAME voice_keyer_dvk_model_test COMMAND voice_keyer_dvk_model_test)

# DVK panel against a fake VoiceKeyer (RFC #4214): F-key playback only
# on a recorded slot, a second press stops, REC acts on the selected slot, the
# status / refusal / transfer text, and the F-key shortcuts.
add_executable(dvk_panel_test
    tests/dvk_panel_test.cpp
    src/core/VoiceKeyerSettings.cpp
    src/gui/DvkPanel.cpp
    src/gui/DvkPanel.h
    # The slot context menu goes through roundMenuTree().
    src/gui/RoundedMenu.cpp
    src/models/VoiceKeyer.cpp
    $<TARGET_OBJECTS:aether_test_tx_coordinator>
    src/models/VoiceKeyer.h
    # DvkPanel.cpp applies theme stylesheets through ThemeManager; pull in the
    # manager + its logging deps so the test links (as cwx_panel_test does).
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(dvk_panel_test PRIVATE src)
target_link_libraries(dvk_panel_test PRIVATE
    Qt6::Core Qt6::Widgets
)
add_test(NAME dvk_panel_test COMMAND dvk_panel_test)
set_tests_properties(dvk_panel_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# dk4dj's #957 WAV decoder, carried into RFC #4214: the untrusted-input boundary
# for imported and dropped-in voice keyer recordings.
add_executable(voice_keyer_wav_decoder_test
    tests/voice_keyer_wav_decoder_test.cpp
    src/core/VoiceKeyerWavDecoder.cpp
    $<TARGET_OBJECTS:aether_test_resampler>
)
target_include_directories(voice_keyer_wav_decoder_test PRIVATE
    src
    ${CMAKE_SOURCE_DIR}/third_party/r8brain
)
target_link_libraries(voice_keyer_wav_decoder_test PRIVATE Qt6::Core)
add_test(NAME voice_keyer_wav_decoder_test COMMAND voice_keyer_wav_decoder_test)

# Radio vs Local voice keyer selection (RFC #4214). Header-only, pure logic.
add_executable(voice_keyer_source_test
    tests/voice_keyer_source_test.cpp
)
target_include_directories(voice_keyer_source_test PRIVATE src)
target_link_libraries(voice_keyer_source_test PRIVATE Qt6::Core)
add_test(NAME voice_keyer_source_test COMMAND voice_keyer_source_test)

# Client-side voice keyer (RFC #4214): recording from the mic tap, preview,
# slot management, WAV import/export, labels persisted in AppSettings.
add_executable(local_voice_keyer_test
    tests/local_voice_keyer_test.cpp
    src/models/LocalVoiceKeyer.cpp
    src/models/LocalVoiceKeyer.h
    src/models/VoiceKeyer.cpp
    src/models/VoiceKeyer.h
    src/core/LocalVoiceKeyerStore.cpp
    src/core/VoiceKeyerSettings.cpp
    src/core/VoiceKeyerWavDecoder.cpp
    $<TARGET_OBJECTS:aether_test_resampler>
    src/core/GeneratedAudioTransmitter.cpp
    $<TARGET_OBJECTS:aether_test_tx_coordinator>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(local_voice_keyer_test PRIVATE
    src
    tests
    ${CMAKE_SOURCE_DIR}/third_party/r8brain
)
target_link_libraries(local_voice_keyer_test PRIVATE Qt6::Core)
add_test(NAME local_voice_keyer_test COMMAND local_voice_keyer_test)

# Shared generated-audio transmitter (RFC #4214): key/send/drain/unkey
# sequencing for Flex, HL2 and Icom route shapes, against a scripted route.
add_executable(generated_audio_transmitter_test
    tests/generated_audio_transmitter_test.cpp
    tests/FakeTxAudioRoute.h
    src/core/GeneratedAudioTransmitter.cpp
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(generated_audio_transmitter_test PRIVATE src tests)
target_link_libraries(generated_audio_transmitter_test PRIVATE Qt6::Core)
add_test(NAME generated_audio_transmitter_test COMMAND generated_audio_transmitter_test)

add_executable(meter_model_test
    tests/meter_model_test.cpp
    $<TARGET_OBJECTS:aether_test_meter_model>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(meter_model_test PRIVATE src)
target_link_libraries(meter_model_test PRIVATE Qt6::Core)
if(UNIX)
    target_link_libraries(meter_model_test PRIVATE pthread)
endif()
set_target_properties(meter_model_test PROPERTIES AUTOMOC ON)
add_test(NAME meter_model_test COMMAND meter_model_test)

# The meter join: kMeterSurfaces against kMeterTable, and the HL2 wiring that
# has to exist for a surface row to be true. Header-only on the consumer side
# and text on the producer side, so it links neither RadioCertification nor the
# backend — see the file's own header for why that is the only way the two
# tables can be compared at all.
add_executable(meter_surfaces_test
    tests/meter_surfaces_test.cpp
)
target_include_directories(meter_surfaces_test PRIVATE src)
target_compile_definitions(meter_surfaces_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(meter_surfaces_test PRIVATE Qt6::Core)
add_test(NAME meter_surfaces_test COMMAND meter_surfaces_test)

# #5499 item 2: socket-free rigctl STRENGTH. Two slice fixtures, two SLC:LEVEL
# meters carrying different values, and an injected backend that only reports a
# connection state — nothing is bound, opened or keyed.
add_executable(rigctl_strength_slevel_test tests/rigctl_strength_slevel_test.cpp)
target_include_directories(rigctl_strength_slevel_test PRIVATE src tests)
target_link_libraries(rigctl_strength_slevel_test PRIVATE
    aethercore Qt6::Core Qt6::Network)
add_test(NAME rigctl_strength_slevel_test COMMAND rigctl_strength_slevel_test)

# Controls that were silently dead without a Flex command plane although the
# radio could serve them another way: each reroute or refusal pinned at the
# model/seam level, with the Flex wire text compared byte-for-byte. Socket-free:
# a stub backend and an unopened RadioConnection; nothing is opened or keyed.
add_executable(reroute_dead_controls_test tests/reroute_dead_controls_test.cpp)
target_include_directories(reroute_dead_controls_test PRIVATE src tests)
# The source root lets it read the MainWindow wiring it cannot construct.
target_compile_definitions(reroute_dead_controls_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(reroute_dead_controls_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME reroute_dead_controls_test COMMAND reroute_dead_controls_test)

# #6653: SmartSDR 4.3 FDVU/FDVL over SmartCAT and rigctld. Injected stub
# backend, protocol objects fed command text. Socket-free, nothing keyed.
add_executable(cat_freedv_mode_tokens_test tests/cat_freedv_mode_tokens_test.cpp)
target_include_directories(cat_freedv_mode_tokens_test PRIVATE src tests)
target_link_libraries(cat_freedv_mode_tokens_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME cat_freedv_mode_tokens_test COMMAND cat_freedv_mode_tokens_test)

# TCI rx_volume in the spec form (trx,channel,dB). Injected stub backend,
# TciProtocol fed command text. Socket-free, nothing keyed.
add_executable(tci_rx_volume_test tests/tci_rx_volume_test.cpp)
target_include_directories(tci_rx_volume_test PRIVATE src tests)
target_link_libraries(tci_rx_volume_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME tci_rx_volume_test COMMAND tci_rx_volume_test)

# #6142: a band-stack recall into DIGU/DIGL leaves the HL2's data-mode AGC
# alone. A real, unconnected Hl2Backend behind RadioModel. Socket-free.
add_executable(hl2_bandstack_digital_agc_test tests/hl2_bandstack_digital_agc_test.cpp)
target_include_directories(hl2_bandstack_digital_agc_test PRIVATE src tests)
target_link_libraries(hl2_bandstack_digital_agc_test PRIVATE
    aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_bandstack_digital_agc_test COMMAND hl2_bandstack_digital_agc_test)

# TCI sql_level in the spec form (trx,dB). Injected stub backend,
# TciProtocol fed command text. Socket-free, nothing keyed.
add_executable(tci_sql_level_test tests/tci_sql_level_test.cpp)
target_include_directories(tci_sql_level_test PRIVATE src tests)
target_link_libraries(tci_sql_level_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME tci_sql_level_test COMMAND tci_sql_level_test)

add_executable(tci_spot_lifetime_test tests/tci_spot_lifetime_test.cpp)
target_include_directories(tci_spot_lifetime_test PRIVATE src tests)
target_compile_definitions(tci_spot_lifetime_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(tci_spot_lifetime_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME tci_spot_lifetime_test COMMAND tci_spot_lifetime_test)

# TCI hw_sensors_enable / hw_sensors (TCI 2.1 §HW_SENSORS): a TciClient text
# sink attached to the production onTextMessage(). Socket-free: nothing is
# bound, opened or keyed.
if(Qt6WebSockets_FOUND)
    add_executable(tci_hw_sensors_test tests/tci_hw_sensors_test.cpp)
    target_include_directories(tci_hw_sensors_test PRIVATE src tests)
    target_link_libraries(tci_hw_sensors_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::WebSockets)
    add_test(NAME tci_hw_sensors_test COMMAND tci_hw_sensors_test)
endif()
# An HL2 pan centre outside receivePanCenterControl stops at the edge, in the
# backend and in the pan model. A real, unconnected Hl2Backend behind
# RadioModel. Socket-free.
add_executable(hl2_pan_center_range_test tests/hl2_pan_center_range_test.cpp)
target_include_directories(hl2_pan_center_range_test PRIVATE src tests)
target_link_libraries(hl2_pan_center_range_test PRIVATE
    aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_pan_center_range_test COMMAND hl2_pan_center_range_test)

# TCI agc_gain in dB and agc_mode words (TCI 2.1 §AGC_GAIN, §AGC_MODE): socket-free
# stub backend and TciProtocol driven by command text. Nothing is bound, opened or keyed.
add_executable(tci_agc_gain_test tests/tci_agc_gain_test.cpp)
target_include_directories(tci_agc_gain_test PRIVATE src tests)
target_link_libraries(tci_agc_gain_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME tci_agc_gain_test COMMAND tci_agc_gain_test)

# #5774: socket-free rigctl `L RF` / `l RF`. An injected backend records the pan
# RF gain it is handed; the pan is materialised through the seam's geometry
# signal. Nothing is bound, opened or keyed.
add_executable(rigctl_rf_gain_pan_test tests/rigctl_rf_gain_pan_test.cpp)
target_include_directories(rigctl_rf_gain_pan_test PRIVATE src tests)
target_link_libraries(rigctl_rf_gain_pan_test PRIVATE
    aethercore Qt6::Core Qt6::Network)
add_test(NAME rigctl_rf_gain_pan_test COMMAND rigctl_rf_gain_pan_test)

# rigctl `M ?` mode-list framing: the bare reply ends with RPRT 0 like Hamlib's
# rigctld. Socket-free, driven by command text on a model with no radio.
add_executable(rigctl_mode_list_rprt_test tests/rigctl_mode_list_rprt_test.cpp)
target_include_directories(rigctl_mode_list_rprt_test PRIVATE src tests)
target_link_libraries(rigctl_mode_list_rprt_test PRIVATE
    aethercore Qt6::Core Qt6::Network)
add_test(NAME rigctl_mode_list_rprt_test COMMAND rigctl_mode_list_rprt_test)

# rigctl `f` answers the nearest Hz, not the truncated one, for a slice whose
# stepped frequency sits a hair below it. Stub backend, no socket, nothing keyed.
add_executable(rigctl_get_freq_round_test tests/rigctl_get_freq_round_test.cpp)
target_include_directories(rigctl_get_freq_round_test PRIVATE src tests)
target_link_libraries(rigctl_get_freq_round_test PRIVATE
    aethercore Qt6::Core Qt6::Network)
add_test(NAME rigctl_get_freq_round_test COMMAND rigctl_get_freq_round_test)

# MON and VOX on the rigctl and TCI roads refuse where the radio declares no
# txMonitorControl / voxControl. Injected backend, no socket, nothing keyed.
add_executable(mon_vox_roads_test tests/mon_vox_roads_test.cpp)
target_include_directories(mon_vox_roads_test PRIVATE src tests)
target_link_libraries(mon_vox_roads_test PRIVATE
    aethercore Qt6::Core Qt6::Network)
add_test(NAME mon_vox_roads_test COMMAND mon_vox_roads_test)

# #7105: rigctl send_morse / stop_morse on a radio with no radio-side text
# buffer key host-timed elements through RadioModel's per-edge CW gates; the
# radio-side keyer still uses CWX. Injected backend, no socket, nothing keyed.
add_executable(rigctl_host_cw_text_test tests/rigctl_host_cw_text_test.cpp)
target_include_directories(rigctl_host_cw_text_test PRIVATE src tests)
target_link_libraries(rigctl_host_cw_text_test PRIVATE
    aethercore Qt6::Core Qt6::Network)
add_test(NAME rigctl_host_cw_text_test COMMAND rigctl_host_cw_text_test)

# #5775 / #5776: the receiver letters (slice tabs, CAT VFO targets) follow a
# backend's capacity declared after connect. Injected backend, no socket.
add_executable(receiver_slot_count_test tests/receiver_slot_count_test.cpp)
target_include_directories(receiver_slot_count_test PRIVATE src tests)
target_link_libraries(receiver_slot_count_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME receiver_slot_count_test COMMAND receiver_slot_count_test)

# Satellite passes and Doppler (RFC #8282): SGP4 against the published check
# values, element files, the shipped list and the element cache. No socket: the
# cache is exercised on a temporary folder and never fetches.
add_executable(satellite_local_test
    tests/satellite_local_test.cpp
)
target_include_directories(satellite_local_test PRIVATE src)
target_compile_definitions(satellite_local_test PRIVATE
    SATELLITES_JSON="${CMAKE_SOURCE_DIR}/resources/satellites.json")
target_link_libraries(satellite_local_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME satellite_local_test COMMAND satellite_local_test)

# The SAT applet (RFC #8282): which pass is shown as time moves on, the later
# list, and where the station position comes from. Socket-free: no folder is
# set, so nothing is fetched.
add_executable(satellite_applet_test
    tests/satellite_applet_test.cpp
    src/gui/SatelliteApplet.cpp
    src/gui/CanonSurface.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
)
target_include_directories(satellite_applet_test PRIVATE src tests)
target_link_libraries(satellite_applet_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network)
set_target_properties(satellite_applet_test PROPERTIES AUTOMOC ON)
add_test(NAME satellite_applet_test COMMAND satellite_applet_test)
set_tests_properties(satellite_applet_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(health_applet_test
    tests/health_applet_test.cpp
    src/gui/HealthApplet.cpp
    $<TARGET_OBJECTS:aether_test_meter_model>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(health_applet_test PRIVATE src)
target_link_libraries(health_applet_test PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test
)
if(UNIX)
    target_link_libraries(health_applet_test PRIVATE pthread)
endif()
set_target_properties(health_applet_test PROPERTIES AUTOMOC ON)
add_test(NAME health_applet_test COMMAND health_applet_test)
set_tests_properties(health_applet_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(meter_applet_capability_test
    tests/meter_applet_capability_test.cpp
    src/gui/MeterApplet.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_meter_model>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(meter_applet_capability_test PRIVATE src)
target_compile_definitions(meter_applet_capability_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(meter_applet_capability_test PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets
)
if(UNIX)
    target_link_libraries(meter_applet_capability_test PRIVATE pthread)
endif()
set_target_properties(meter_applet_capability_test PROPERTIES AUTOMOC ON)
add_test(NAME meter_applet_capability_test COMMAND meter_applet_capability_test)
set_tests_properties(meter_applet_capability_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(meter_applet_voltage_state_test
    tests/meter_applet_voltage_state_test.cpp
    src/gui/MeterApplet.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_meter_model>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(meter_applet_voltage_state_test PRIVATE src)
target_link_libraries(meter_applet_voltage_state_test PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets
)
if(UNIX)
    target_link_libraries(meter_applet_voltage_state_test PRIVATE pthread)
endif()
set_target_properties(meter_applet_voltage_state_test PROPERTIES AUTOMOC ON)
target_compile_definitions(meter_applet_voltage_state_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME meter_applet_voltage_state_test COMMAND meter_applet_voltage_state_test)
set_tests_properties(meter_applet_voltage_state_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Demo-mode SimBackend lifecycle test (RFC #4288, Phase 1). SimBackend was once
# wire-free, but Path B (RFC #4288) had it own a RadioConnection + PanadapterStream,
# so it no longer links against a hand-picked subset of sources: those pull in
# RadioDiscovery.h (<QUdpSocket>) at compile time and RadioConnection/PanadapterStream
# symbols at link time. Link aethercore (which already contains SimBackend, NoiseMixer,
# RadioConnection and PanadapterStream) exactly like flex_backend_lifecycle_test does,
# so the dependency closure is resolved by the library rather than re-listed here.
add_executable(sim_backend_test tests/sim_backend_test.cpp)
target_include_directories(sim_backend_test PRIVATE src)
target_link_libraries(sim_backend_test PRIVATE aethercore Qt6::Core Qt6::Test)
if(UNIX)
    target_link_libraries(sim_backend_test PRIVATE pthread)
endif()
set_target_properties(sim_backend_test PROPERTIES AUTOMOC ON)
add_test(NAME sim_backend_test COMMAND sim_backend_test)

# Demo-mode signal engine — pure pattern generator (RFC #4288, Phase 2a).
add_executable(spectrum_pattern_test
    tests/spectrum_pattern_test.cpp
    src/core/backends/sim/SpectrumPatternGenerator.cpp
)
target_include_directories(spectrum_pattern_test PRIVATE src)
target_link_libraries(spectrum_pattern_test PRIVATE Qt6::Core)
if(UNIX)
    target_link_libraries(spectrum_pattern_test PRIVATE pthread)
endif()
add_test(NAME spectrum_pattern_test COMMAND spectrum_pattern_test)

add_executable(noise_mixer_test
    tests/noise_mixer_test.cpp
    src/core/backends/sim/NoiseMixer.cpp
)
target_include_directories(noise_mixer_test PRIVATE src)
target_link_libraries(noise_mixer_test PRIVATE Qt6::Core)
if(UNIX)
    target_link_libraries(noise_mixer_test PRIVATE pthread)
endif()
add_test(NAME noise_mixer_test COMMAND noise_mixer_test)

add_executable(vu_meter_settings_test
    tests/vu_meter_settings_test.cpp
    src/gui/CrossNeedleMeterSettings.cpp
    src/gui/VuMeterSettings.cpp
)
target_include_directories(vu_meter_settings_test PRIVATE src)
target_link_libraries(vu_meter_settings_test PRIVATE Qt6::Core)
add_test(NAME vu_meter_settings_test COMMAND vu_meter_settings_test)

# Socket-free: what a new install starts with, and the PWR meter's face
# following the app theme (#8251).
add_executable(new_install_defaults_test
    tests/new_install_defaults_test.cpp
    src/gui/NewInstallDefaults.cpp
    src/gui/VuMeterSettings.cpp
    src/gui/CrossNeedleMeterApplet.cpp
    src/gui/CrossNeedleMeterSettings.cpp
    src/gui/CrossNeedleMeterWidget.cpp
    src/gui/CrossNeedleMeterGeometry.cpp
    src/gui/CrossNeedleRangeSelector.cpp
    src/gui/AnalogMeterFaceTheme.cpp
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(new_install_defaults_test PRIVATE src tests)
target_link_libraries(new_install_defaults_test PRIVATE aethercore Qt6::Widgets Qt6::Test)
set_target_properties(new_install_defaults_test PROPERTIES AUTOMOC ON)
add_test(NAME new_install_defaults_test COMMAND new_install_defaults_test)
set_tests_properties(new_install_defaults_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# LAN source-family selection, without binding sockets or contacting a radio.
add_executable(flex_lan_bind_address_test tests/flex_lan_bind_address_test.cpp)
target_include_directories(flex_lan_bind_address_test PRIVATE src)
target_link_libraries(flex_lan_bind_address_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME flex_lan_bind_address_test COMMAND flex_lan_bind_address_test)

# Socket-free SmartLink account, transport and certificate lifecycle.
add_executable(flex_wan_session_test tests/flex_wan_session_test.cpp)
target_include_directories(flex_wan_session_test PRIVATE src tests)
target_link_libraries(flex_wan_session_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(flex_wan_session_test PROPERTIES AUTOMOC ON)
add_test(NAME flex_wan_session_test COMMAND flex_wan_session_test)
set_tests_properties(flex_wan_session_test PROPERTIES TIMEOUT 30)

# Socket-free production LAN lifecycle, cancellation and Demo integration.
add_executable(flex_lan_session_test tests/flex_lan_session_test.cpp)
target_include_directories(flex_lan_session_test PRIVATE src tests)
target_link_libraries(flex_lan_session_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(flex_lan_session_test PROPERTIES AUTOMOC ON)
add_test(NAME flex_lan_session_test COMMAND flex_lan_session_test)
set_tests_properties(flex_lan_session_test PROPERTIES TIMEOUT 45)

# Typed D-STAR requests against an in-memory command writer.
add_executable(digital_voice_control_test tests/digital_voice_control_test.cpp)
target_include_directories(digital_voice_control_test PRIVATE src tests)
target_link_libraries(digital_voice_control_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(digital_voice_control_test PROPERTIES AUTOMOC ON)
add_test(NAME digital_voice_control_test COMMAND digital_voice_control_test)
set_tests_properties(digital_voice_control_test PROPERTIES TIMEOUT 30)

add_executable(flex_command_session_test tests/flex_command_session_test.cpp)
target_include_directories(flex_command_session_test PRIVATE src)
target_link_libraries(flex_command_session_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(flex_command_session_test PROPERTIES AUTOMOC ON)
add_test(NAME flex_command_session_test COMMAND flex_command_session_test)
set_tests_properties(flex_command_session_test PROPERTIES TIMEOUT 30)

# Session boundary parser regression: in-memory QTcpSocket subclass only;
# no descriptor, listener, network peer, or radio is opened.
add_executable(radio_connection_session_test tests/radio_connection_session_test.cpp)
target_include_directories(radio_connection_session_test PRIVATE src)
target_link_libraries(radio_connection_session_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(radio_connection_session_test PROPERTIES AUTOMOC ON)
add_test(NAME radio_connection_session_test COMMAND radio_connection_session_test)

# Opt-in Qt transport diagnostic: binds only localhost TCP on an ephemeral
# port; no radio discovery or hardware. Disabled in the default test graph.
option(AETHER_ENABLE_FLEX_RETRY_SOCKET_TEST "Build localhost Flex TCP retry diagnostic" OFF)
if(AETHER_ENABLE_FLEX_RETRY_SOCKET_TEST)
    add_executable(radio_connection_retry_test tests/radio_connection_retry_test.cpp)
    target_include_directories(radio_connection_retry_test PRIVATE src)
    target_link_libraries(radio_connection_retry_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
    set_target_properties(radio_connection_retry_test PROPERTIES AUTOMOC ON)
    add_test(NAME radio_connection_retry_test COMMAND radio_connection_retry_test)
    set_tests_properties(radio_connection_retry_test PROPERTIES TIMEOUT 120)
endif()

# Socket-free production decoder -> backend -> model path on the actual worker.
add_executable(flex_receive_path_test tests/flex_receive_path_test.cpp)
target_include_directories(flex_receive_path_test PRIVATE src tests)
target_link_libraries(flex_receive_path_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME flex_receive_path_test COMMAND flex_receive_path_test)

add_executable(flex_backend_lifecycle_test tests/flex_backend_lifecycle_test.cpp)
target_include_directories(flex_backend_lifecycle_test PRIVATE src)
target_link_libraries(flex_backend_lifecycle_test PRIVATE aethercore Qt6::Core)
set_target_properties(flex_backend_lifecycle_test PROPERTIES AUTOMOC ON)
add_test(NAME flex_backend_lifecycle_test COMMAND flex_backend_lifecycle_test)

# A pending client dBm request must retain a mismatching radio range for timeout
# reconciliation and yield before a radio-authoritative band-stack restore.
add_executable(panadapter_dbm_range_test tests/panadapter_dbm_range_test.cpp)
target_include_directories(panadapter_dbm_range_test PRIVATE src)
target_link_libraries(panadapter_dbm_range_test PRIVATE aethercore Qt6::Core)
set_target_properties(panadapter_dbm_range_test PROPERTIES AUTOMOC ON)
add_test(NAME panadapter_dbm_range_test COMMAND panadapter_dbm_range_test)

add_executable(panadapter_late_packet_test tests/panadapter_late_packet_test.cpp)
target_include_directories(panadapter_late_packet_test PRIVATE src)
target_link_libraries(panadapter_late_packet_test PRIVATE aethercore Qt6::Core)
set_target_properties(panadapter_late_packet_test PROPERTIES AUTOMOC ON)
add_test(NAME panadapter_late_packet_test COMMAND panadapter_late_packet_test)

# wirePanadapter() can see the placeholder SpectrumWidget more than once. The
# helper keeps one timer/path per widget while retaining separate per-pan timers.
add_executable(owned_single_shot_timer_test tests/owned_single_shot_timer_test.cpp)
target_include_directories(owned_single_shot_timer_test PRIVATE src)
target_link_libraries(owned_single_shot_timer_test PRIVATE Qt6::Core Qt6::Test)
add_test(NAME owned_single_shot_timer_test COMMAND owned_single_shot_timer_test)

# Socket-free LAN/WAN ingress, display ownership and lifecycle regressions.
add_executable(flex_display_observation_test tests/flex_display_observation_test.cpp)
target_include_directories(flex_display_observation_test PRIVATE src tests)
target_link_libraries(flex_display_observation_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(flex_display_observation_test PROPERTIES AUTOMOC ON)
add_test(NAME flex_display_observation_test COMMAND flex_display_observation_test)

# A pan added after the first shows the RF gain its model already holds (#7816).
# Socket-free. AETHER_SOURCE_DIR because the last block reads
# MainWindow_Session.cpp as text: MainWindow cannot be built in a test, so that
# block pins the panadapterAdded seed.
add_executable(pan_rf_gain_seed_test tests/pan_rf_gain_seed_test.cpp)
target_include_directories(pan_rf_gain_seed_test PRIVATE src tests)
target_compile_definitions(pan_rf_gain_seed_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(pan_rf_gain_seed_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(pan_rf_gain_seed_test PROPERTIES AUTOMOC ON)
add_test(NAME pan_rf_gain_seed_test COMMAND pan_rf_gain_seed_test)

# aetherd RFC 2.3 template — pan decode/normalize chain (incl. wnb_level guard).
add_executable(aetherd_pan_decode_test tests/aetherd_pan_decode_test.cpp)
target_include_directories(aetherd_pan_decode_test PRIVATE src)
target_link_libraries(aetherd_pan_decode_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(aetherd_pan_decode_test PROPERTIES AUTOMOC ON)
add_test(NAME aetherd_pan_decode_test COMMAND aetherd_pan_decode_test)

# Socket-free continuous rate/stereo conversion, independent of WebSockets.
add_executable(tci_rx_converter_test
    tests/tci_rx_converter_test.cpp
    src/core/TciRxConverter.cpp
    $<TARGET_OBJECTS:aether_test_resampler>)
target_include_directories(tci_rx_converter_test PRIVATE src third_party/r8brain)
target_link_libraries(tci_rx_converter_test PRIVATE Qt6::Core)
add_test(NAME tci_rx_converter_test COMMAND tci_rx_converter_test)

if(Qt6WebSockets_FOUND)

    # Socket-free production TCI RX routing/encoding. The binary transport is
    # injected; QWebSocket objects remain unopened and no radio is connected.
    add_executable(tci_rx_audio_test tests/tci_rx_audio_test.cpp)
    target_include_directories(tci_rx_audio_test PRIVATE src tests)
    target_link_libraries(tci_rx_audio_test PRIVATE
        aethercore Qt6::Core Qt6::Network Qt6::WebSockets)
    add_test(NAME tci_rx_audio_test COMMAND tci_rx_audio_test)

    add_executable(tci_host_iq_test tests/tci_host_iq_test.cpp)
    target_include_directories(tci_host_iq_test PRIVATE src tests)
    target_link_libraries(tci_host_iq_test PRIVATE
        aethercore Qt6::Core Qt6::Network Qt6::WebSockets)
    add_test(NAME tci_host_iq_test COMMAND tci_host_iq_test)

    add_executable(tci_trxmap_test tests/tci_trxmap_test.cpp)
    target_include_directories(tci_trxmap_test PRIVATE src)
    target_link_libraries(tci_trxmap_test PRIVATE aethercore Qt6::Core)
    add_test(NAME tci_trxmap_test COMMAND tci_trxmap_test)

    # Socket-free: the tx_sensors gate (TciServer::txSensorsKeyed) against the
    # real RadioModel, and the TX ownership reset on disconnect. No TciServer
    # is started; no listener, client or radio.
    add_executable(tci_tx_sensors_gate_test tests/tci_tx_sensors_gate_test.cpp)
    target_include_directories(tci_tx_sensors_gate_test PRIVATE src tests)
    target_link_libraries(tci_tx_sensors_gate_test PRIVATE aethercore Qt6::Core)
    add_test(NAME tci_tx_sensors_gate_test COMMAND tci_tx_sensors_gate_test)

    add_executable(tci_automation_test tests/tci_automation_test.cpp)
    target_include_directories(tci_automation_test PRIVATE src tests)
    target_link_libraries(tci_automation_test PRIVATE
        aethercore Qt6::Core Qt6::Network Qt6::WebSockets
    )
    add_test(NAME tci_automation_test COMMAND tci_automation_test)

    # Socket-owning test: aetherd's own network listener is the subject. It
    # binds 127.0.0.1 on an EPHEMERAL port and a local socket in a private
    # runtime directory, with in-process clients only: the certificate pin,
    # pairing, the paired token, a change mirrored between a local and a
    # network client, the session budget and frame rules. Skips (77) without
    # the openssl tool that makes its throwaway certificate.
    add_executable(remote_control_loopback_test tests/remote_control_loopback_test.cpp)
    target_include_directories(remote_control_loopback_test PRIVATE src)
    target_link_libraries(remote_control_loopback_test PRIVATE
        aethercore Qt6::Core Qt6::Network Qt6::WebSockets)
    add_test(NAME remote_control_loopback_test COMMAND remote_control_loopback_test)
    set_tests_properties(remote_control_loopback_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)

    # Socket-owning test: the remote-engine backend (family "aetherd",
    # aetherd-remote-backend.md) against an in-process aetherd on 127.0.0.1 and
    # an EPHEMERAL port, with a fake receive target and in-process clients only:
    # the silent connect (also through a real RadioModel), disconnect sending
    # nothing, intents paced 1/ms for 3 s inside the client bucket, a conflict
    # retried, slice add/remove and resync, the certificate pin. Skips (77)
    # without the openssl tool or when it cannot bind.
    add_executable(aetherd_remote_engine_loopback_test tests/aetherd_remote_engine_loopback_test.cpp)
    target_include_directories(aetherd_remote_engine_loopback_test PRIVATE src tests)
    target_link_libraries(aetherd_remote_engine_loopback_test PRIVATE
        aethercore Qt6::Core Qt6::Network Qt6::WebSockets Qt6::Test)
    add_test(NAME aetherd_remote_engine_loopback_test COMMAND aetherd_remote_engine_loopback_test)
    set_tests_properties(aetherd_remote_engine_loopback_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)

    add_executable(aetherd_remote_pairing_policy_test tests/aetherd_remote_pairing_policy_test.cpp)
    target_include_directories(aetherd_remote_pairing_policy_test PRIVATE src tests)
    target_link_libraries(aetherd_remote_pairing_policy_test PRIVATE
        aethercore Qt6::Core Qt6::Network Qt6::WebSockets)
    add_test(NAME aetherd_remote_pairing_policy_test COMMAND aetherd_remote_pairing_policy_test)

    # Socket-owning test: desktop pairing with our own in-process engine.
    # A QLocalServer uses a unique name, and a QWebSocketServer binds a TCP
    # ephemeral port on 127.0.0.1. Skips (77) without openssl or on bind failure.
    add_executable(aetherd_remote_pairing_client_test tests/aetherd_remote_pairing_client_test.cpp)
    target_include_directories(aetherd_remote_pairing_client_test PRIVATE src tests)
    target_link_libraries(aetherd_remote_pairing_client_test PRIVATE
        aethercore Qt6::Core Qt6::Network Qt6::WebSockets)
    add_test(NAME aetherd_remote_pairing_client_test COMMAND aetherd_remote_pairing_client_test)
    set_tests_properties(aetherd_remote_pairing_client_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)

    # Socket-owning test: our own TCI server is the subject, so this is inside
    # the AGENTS.md carve-out. It binds an EPHEMERAL TCP port (QWebSocketServer
    # via TciServer::start(0)) on QHostAddress::Any, with local 127.0.0.1 clients to
    # it in-process — no fixed port, no external peer, no fake radio firmware.
    # Each case that binds fails fast when it cannot, rather than consuming the
    # test timeout.
    add_executable(tci_server_review_test tests/tci_server_review_test.cpp)
    target_include_directories(tci_server_review_test PRIVATE src tests)
    target_link_libraries(tci_server_review_test PRIVATE
        aethercore Qt6::Core Qt6::Network Qt6::WebSockets
    )
    add_test(NAME tci_server_review_test COMMAND tci_server_review_test)
    set_tests_properties(tci_server_review_test PROPERTIES TIMEOUT 45)

    # The opt-in extension set: enable, capability list, per-client gate.
    # Socket-free; the transport is injected.
    add_executable(tci_extension_set_test tests/tci_extension_set_test.cpp)
    target_include_directories(tci_extension_set_test PRIVATE src tests)
    target_link_libraries(tci_extension_set_test PRIVATE
        aethercore Qt6::Core Qt6::Network Qt6::WebSockets)
    add_test(NAME tci_extension_set_test COMMAND tci_extension_set_test)

    # A client that never enables the set gets the same bytes as from a server
    # without it. Socket-free; `--print-transcript` dumps them for a diff.
    add_executable(tci_extension_zero_traffic_test tests/tci_extension_zero_traffic_test.cpp)
    target_include_directories(tci_extension_zero_traffic_test PRIVATE src tests)
    target_link_libraries(tci_extension_zero_traffic_test PRIVATE
        aethercore Qt6::Core Qt6::Network Qt6::WebSockets)
    add_test(NAME tci_extension_zero_traffic_test COMMAND tci_extension_zero_traffic_test)

    # The extension set's HL2 hardware group (aethersdr_hl2_*).
    add_executable(tci_ext_hl2_hw_test tests/tci_ext_hl2_hw_test.cpp)
    target_include_directories(tci_ext_hl2_hw_test PRIVATE src tests)
    target_link_libraries(tci_ext_hl2_hw_test PRIVATE
        aethercore Qt6::Core Qt6::Network Qt6::WebSockets)
    add_test(NAME tci_ext_hl2_hw_test COMMAND tci_ext_hl2_hw_test)

    # The extension set's TX passband group (aethersdr_tx_filter_band).
    add_executable(tci_ext_tx_passband_test tests/tci_ext_tx_passband_test.cpp)
    target_include_directories(tci_ext_tx_passband_test PRIVATE src tests)
    target_link_libraries(tci_ext_tx_passband_test PRIVATE
        aethercore Qt6::Core Qt6::Network Qt6::WebSockets)
    add_test(NAME tci_ext_tx_passband_test COMMAND tci_ext_tx_passband_test)

    # The extension set's receive gain and overload groups.
    add_executable(tci_ext_rx_gain_test tests/tci_ext_rx_gain_test.cpp)
    target_include_directories(tci_ext_rx_gain_test PRIVATE src tests)
    target_link_libraries(tci_ext_rx_gain_test PRIVATE
        aethercore Qt6::Core Qt6::Network Qt6::WebSockets)
    add_test(NAME tci_ext_rx_gain_test COMMAND tci_ext_rx_gain_test)
    # The extension set's antenna groups (aethersdr_rx_antenna, aethersdr_tx_antenna).
    add_executable(tci_ext_antennas_test tests/tci_ext_antennas_test.cpp)
    target_include_directories(tci_ext_antennas_test PRIVATE src tests)
    target_link_libraries(tci_ext_antennas_test PRIVATE
        aethercore Qt6::Core Qt6::Network Qt6::WebSockets)
    add_test(NAME tci_ext_antennas_test COMMAND tci_ext_antennas_test)
    # The extension set's span group (aethersdr_rx_span_rates, aethersdr_rx_span).
    add_executable(tci_ext_span_test tests/tci_ext_span_test.cpp)
    target_include_directories(tci_ext_span_test PRIVATE src tests)
    target_link_libraries(tci_ext_span_test PRIVATE
        aethercore Qt6::Core Qt6::Network Qt6::WebSockets)
    add_test(NAME tci_ext_span_test COMMAND tci_ext_span_test)
    # The extension set's transmit ceiling (aethersdr_tx_power_max).
    add_executable(tci_ext_tx_power_max_test tests/tci_ext_tx_power_max_test.cpp)
    target_include_directories(tci_ext_tx_power_max_test PRIVATE src tests)
    target_link_libraries(tci_ext_tx_power_max_test PRIVATE
        aethercore Qt6::Core Qt6::Network Qt6::WebSockets)
    add_test(NAME tci_ext_tx_power_max_test COMMAND tci_ext_tx_power_max_test)
endif()

# HL2 SSB modulator: the wire-facing sideband sign and modulator correctness.
add_executable(hl2_txdsp_test tests/hl2_txdsp_test.cpp)
target_include_directories(hl2_txdsp_test PRIVATE src)
target_link_libraries(hl2_txdsp_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_txdsp_test COMMAND hl2_txdsp_test)

# A low-rate capture device (24/16 kHz, e.g. a Bluetooth headset) delivers two
# DSP blocks per poll; the TXA channel must not be exchanged back-to-back.
add_executable(hl2_txdsp_capture_burst_test tests/hl2_txdsp_capture_burst_test.cpp)
target_include_directories(hl2_txdsp_capture_burst_test PRIVATE src tests)
target_link_libraries(hl2_txdsp_capture_burst_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_txdsp_capture_burst_test COMMAND hl2_txdsp_capture_burst_test)
# 77 = a rate case saw the worker stalled by machine load (sanitizer lane):
# inconclusive, not failed. An underrun still fails.
set_tests_properties(hl2_txdsp_capture_burst_test PROPERTIES SKIP_RETURN_CODE 77)

# What the operator's transmitted audio gets from TXA (#5911): passband shape
# per mode and the onset. 77 = starved by machine load.
add_executable(hl2_tx_passband_onset_test tests/hl2_tx_passband_onset_test.cpp)
target_include_directories(hl2_tx_passband_onset_test PRIVATE src tests)
target_link_libraries(hl2_tx_passband_onset_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_tx_passband_onset_test COMMAND hl2_tx_passband_onset_test)
set_tests_properties(hl2_tx_passband_onset_test PROPERTIES SKIP_RETURN_CODE 77)

# Transmit latency of the HL2's WDSP TXA channel, offline (#6052): tone onset
# and impulse delay read off emitted IQ, plus the sideband suppression the
# latency choices must not cost.
add_executable(hl2_tx_latency_test tests/hl2_tx_latency_test.cpp)
target_include_directories(hl2_tx_latency_test PRIVATE src)
target_link_libraries(hl2_tx_latency_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_tx_latency_test COMMAND hl2_tx_latency_test)

# While keyed, a TX mode, TX filter or TX-slice change is refused (a
# mid-over bandpass swap splatters); unkeyed it applies at once. Real
# backend, socket-free, nothing on air. 77 = starved by machine load.
add_executable(hl2_tx_keyed_mode_change_test tests/hl2_tx_keyed_mode_change_test.cpp)
target_include_directories(hl2_tx_keyed_mode_change_test PRIVATE src tests)
target_link_libraries(hl2_tx_keyed_mode_change_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_tx_keyed_mode_change_test COMMAND hl2_tx_keyed_mode_change_test)
set_tests_properties(hl2_tx_keyed_mode_change_test PROPERTIES SKIP_RETURN_CODE 77)

# not registered: manual measurement tool. A mode or passband change on a
# running TXA channel, call by call. Real-time paced, minutes long.
add_executable(hl2_tx_keyed_mode_change_measure EXCLUDE_FROM_ALL tests/hl2_tx_keyed_mode_change_measure.cpp)
target_include_directories(hl2_tx_keyed_mode_change_measure PRIVATE src tests)
target_link_libraries(hl2_tx_keyed_mode_change_measure PRIVATE aethercore Qt6::Core)

# WdspChannel's TXA voice stages, offline on the product's channel: every
# stage off is identical to no stages, then each stage's effect, latency,
# refusals and allocations. No socket, no radio.
add_executable(wdsp_tx_stages_test tests/wdsp_tx_stages_test.cpp)
target_include_directories(wdsp_tx_stages_test PRIVATE src)
target_link_libraries(wdsp_tx_stages_test PRIVATE aethercore Qt6::Core)
add_test(NAME wdsp_tx_stages_test COMMAND wdsp_tx_stages_test)
set_tests_properties(wdsp_tx_stages_test PROPERTIES TIMEOUT 600)

# The transmit channel's IQ hashed per mode and control sequence; builds
# without the stage API so a tree without the stages can produce the
# expected hashes (--expect). Alone it checks in-process repeatability.
add_executable(wdsp_tx_stages_identity_test tests/wdsp_tx_stages_identity_test.cpp)
target_include_directories(wdsp_tx_stages_identity_test PRIVATE src)
target_link_libraries(wdsp_tx_stages_identity_test PRIVATE aethercore Qt6::Core)
add_test(NAME wdsp_tx_stages_identity_test COMMAND wdsp_tx_stages_identity_test)

# Hl2TxDsp's gate on the stages: voice modes and microphone audio only, a
# change while keyed held until reset(), never a rebuild.
add_executable(hl2_tx_stages_gate_test tests/hl2_tx_stages_gate_test.cpp)
target_include_directories(hl2_tx_stages_gate_test PRIVATE src tests)
target_link_libraries(hl2_tx_stages_gate_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_tx_stages_gate_test COMMAND hl2_tx_stages_gate_test)

# The radio's voice-stage meters (#7524 condition 3): readings, publication
# on the compiled WDSP, and the backend's names. Socket-free.
add_executable(hl2_tx_stage_meters_test tests/hl2_tx_stage_meters_test.cpp)
target_include_directories(hl2_tx_stage_meters_test PRIVATE src tests)
target_link_libraries(hl2_tx_stage_meters_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME hl2_tx_stage_meters_test COMMAND hl2_tx_stage_meters_test)

# The maxi owner policy wired to the stages: one owner per function between
# the AetherTX strip and the radio, per block, never two (exhaustive).
add_executable(hl2_tx_voice_owners_test tests/hl2_tx_voice_owners_test.cpp)
target_compile_definitions(hl2_tx_voice_owners_test PRIVATE
    CLARITY_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/clarity")
target_include_directories(hl2_tx_voice_owners_test PRIVATE src tests)
target_link_libraries(hl2_tx_voice_owners_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_tx_voice_owners_test COMMAND hl2_tx_voice_owners_test)

# Hl2TxDsp's IQ hashed with nothing wanted; builds on origin/main too, so
# --expect proves the default byte-identical across the two builds.
add_executable(hl2_tx_voice_identity_test tests/hl2_tx_voice_identity_test.cpp)
target_include_directories(hl2_tx_voice_identity_test PRIVATE src tests)
target_link_libraries(hl2_tx_voice_identity_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_tx_voice_identity_test COMMAND hl2_tx_voice_identity_test)

# The #7524 ruling's routing and ships-off conditions on Hl2TxDsp: voice
# modes and voice sources get the radio's stages, digital and CW bypass
# them, and nothing is requested on a fresh install or after an update.
add_executable(hl2_tx_voice_routing_test tests/hl2_tx_voice_routing_test.cpp)
target_include_directories(hl2_tx_voice_routing_test PRIVATE src tests)
target_link_libraries(hl2_tx_voice_routing_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_tx_voice_routing_test COMMAND hl2_tx_voice_routing_test)

# Measurement tool, not a test (no add_test): the radio-stage release
# transients and the radio-vs-strip level match (hl2-lab
# runs/maxi-release-steps-2026-11). Real-time paced, minutes long; out of
# `all`, built by name (--target hl2_tx_release_measure).
add_executable(hl2_tx_release_measure EXCLUDE_FROM_ALL tests/hl2_tx_release_measure.cpp)
target_include_directories(hl2_tx_release_measure PRIVATE src tests)
target_link_libraries(hl2_tx_release_measure PRIVATE aethercore Qt6::Core)

# radiocert's measurement primitives. Header-only by design so this needs no
# Qt and no link against aethercore — see the test's header comment for why it
# exists at all (both shipped bugs in the diagnostic were in this arithmetic).
add_executable(radio_certification_math_test tests/radio_certification_math_test.cpp)
target_include_directories(radio_certification_math_test PRIVATE src)
add_test(NAME radio_certification_math_test COMMAND radio_certification_math_test)

# Explicit opt-in hpsdrsim TX proof. It is excluded from the default graph
# because it requires the external GPL simulator and intentionally keys its
# simulated transmitter. Enable only after starting `./hpsdrsim -hermeslite2
# -P1`; the source fingerprints the simulator before allowing keying.
#
# An option() rather than the EXCLUDE_FROM_ALL convention the live probes
# above use, on purpose: when enabled this must stay a REGISTERED test so the
# SKIP_RETURN_CODE 77 accounting below keeps a missing simulator visibly
# Skipped rather than silently green. The weekly sanitizer lanes enable it for
# compile coverage; without a simulator it skips honestly there.
option(AETHER_ENABLE_HL2_TX_LOOPBACK_TEST
       "Build and register the opt-in hpsdrsim HL2 TX loopback test" OFF)
if(AETHER_ENABLE_HL2_TX_LOOPBACK_TEST)
    add_executable(hl2_tx_loopback_test tests/hl2_tx_loopback_test.cpp)
    target_include_directories(hl2_tx_loopback_test PRIVATE src)
    target_link_libraries(hl2_tx_loopback_test
        PRIVATE aethercore Qt6::Core Qt6::Network)
    add_test(NAME hl2_tx_loopback_test COMMAND hl2_tx_loopback_test)
    # A missing simulator is an honest skip, never a passing TX proof.
    set_tests_properties(hl2_tx_loopback_test PROPERTIES SKIP_RETURN_CODE 77)

    # The DSP read-back against a real gateware implementation. Behind the same
    # flag because it shares the fixture, though unlike the loopback test it
    # never keys — every control it drives is receive-side.
    #
    # SOCKETS THIS TEST BINDS, per the socket-test canon: it binds an EPHEMERAL
    # IPv4 UDP socket (port 0, kernel-assigned) and sends Metis discovery to
    # UDP 1024 on the simulator host — 127.0.0.1 unless AETHER_HL2_SIM_HOST
    # overrides it. It listens only for replies from the host it probed, and
    # requires hpsdrsim's synthetic AA:BB:CC:DD:88:FF before connecting, so it
    # cannot drive a real radio that happens to answer. No listening server, no
    # fixed local port, no outbound connection beyond that host.
    add_executable(hl2_dsp_readback_sim_test tests/hl2_dsp_readback_sim_test.cpp)
    target_include_directories(hl2_dsp_readback_sim_test PRIVATE src)
    target_link_libraries(hl2_dsp_readback_sim_test
        PRIVATE aethercore Qt6::Core Qt6::Network)
    add_test(NAME hl2_dsp_readback_sim_test COMMAND hl2_dsp_readback_sim_test)
    set_tests_properties(hl2_dsp_readback_sim_test PROPERTIES SKIP_RETURN_CODE 77)
endif()

# A killed AetherSDR must still send metis-stop, or the radio streams at a dead
# host until power-cycled. Opt-in: the Python driver binds an EPHEMERAL UDP port
# on 127.0.0.1, runs a real MetisClient against it in a child process, kills
# the child and listens for the stop. Nothing else is contacted. Exit 77 = the
# driver could not bind.
option(AETHER_ENABLE_HL2_SIGNAL_STOP_TEST
       "Build and register the opt-in HL2 signal-stop process test" OFF)
if(AETHER_ENABLE_HL2_SIGNAL_STOP_TEST)
    # not registered: child executable launched by the opt-in Python test driver.
    add_executable(hl2_signal_stop_child tests/hl2_signal_stop_child.cpp)
    target_include_directories(hl2_signal_stop_child PRIVATE src)
    target_link_libraries(hl2_signal_stop_child PRIVATE aethercore Qt6::Core Qt6::Network)
    find_package(Python3 COMPONENTS Interpreter)
    if(NOT WIN32 AND Python3_Interpreter_FOUND)
        add_test(NAME hl2_signal_stop_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/hl2_signal_stop_test.py
                         $<TARGET_FILE:hl2_signal_stop_child>)
        set_tests_properties(hl2_signal_stop_test PROPERTIES SKIP_RETURN_CODE 77)
    endif()
endif()

# #4954 RX half: the HL2 publishes one receive input, ANT, on every slice; RF1 is
# never offered for receive. Constructed backend, no socket, nothing keyed.
add_executable(hl2_rx_antenna_test tests/hl2_rx_antenna_test.cpp)
target_include_directories(hl2_rx_antenna_test PRIVATE src tests)
target_link_libraries(hl2_rx_antenna_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_rx_antenna_test COMMAND hl2_rx_antenna_test)

add_executable(hl2_tx_gate_test tests/hl2_tx_gate_test.cpp)
target_include_directories(hl2_tx_gate_test PRIVATE src)
target_link_libraries(hl2_tx_gate_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_tx_gate_test COMMAND hl2_tx_gate_test)

# #5065: scheduled CW edges land at their EP2 sample plus a fixed lead; a late
# down shifts the over, past the bound it is refused; cap and flushes. Socket-free.
add_executable(hl2_cw_edge_timing_test tests/hl2_cw_edge_timing_test.cpp)
target_include_directories(hl2_cw_edge_timing_test PRIVATE src tests)
target_link_libraries(hl2_cw_edge_timing_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_cw_edge_timing_test COMMAND hl2_cw_edge_timing_test)

# #5065, the issue's case: a real IambicKeyer, its edges hopping through a
# blocked main thread to Hl2Backend, frames built at the wall-clock EP2 rate.
# Socket-free, nothing keyed. Skipped (77) when the host cannot meet the
# measured wall-clock precondition; never passed in that case.
add_executable(hl2_cw_gui_stall_test tests/hl2_cw_gui_stall_test.cpp)
target_include_directories(hl2_cw_gui_stall_test PRIVATE src tests)
target_link_libraries(hl2_cw_gui_stall_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_cw_gui_stall_test COMMAND hl2_cw_gui_stall_test)
set_tests_properties(hl2_cw_gui_stall_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)

# #7245: scheduled CW elements through RadioModel with real per-element
# completions: an element outlives its key-up until its release is on EP2,
# a paddle release leaves a straight-key hold keyed, revocation at the writer.
add_executable(hl2_cw_element_completion_test tests/hl2_cw_element_completion_test.cpp)
target_include_directories(hl2_cw_element_completion_test PRIVATE src tests)
target_link_libraries(hl2_cw_element_completion_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_cw_element_completion_test COMMAND hl2_cw_element_completion_test)

# #5386, #6105: RIT shifts its own receiver's receive path, XIT the TX NCO
# register while its receiver transmits, each without touching the other.
# Constructed backend only — no socket, no DSP, nothing keyed.
add_executable(hl2_rit_xit_test tests/hl2_rit_xit_test.cpp)
target_include_directories(hl2_rit_xit_test PRIVATE src tests)
target_link_libraries(hl2_rit_xit_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_rit_xit_test COMMAND hl2_rit_xit_test)

# #4954: the HL2 transmit output, ANT or RF1 (PA off). Wire banks from the
# transport's own builder and a constructed backend — no socket, nothing keyed.
add_executable(hl2_tx_route_test tests/hl2_tx_route_test.cpp)
target_include_directories(hl2_tx_route_test PRIVATE src tests)
target_link_libraries(hl2_tx_route_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_tx_route_test COMMAND hl2_tx_route_test)

# HL2 receive gain while transmitting (0x0e): the wire
# bank, a model of ad9866.v's FAST_LNA gain choice, and a constructed backend.
# No socket, nothing keyed on any radio.
add_executable(hl2_rx_gain_during_tx_test tests/hl2_rx_gain_during_tx_test.cpp)
target_include_directories(hl2_rx_gain_during_tx_test PRIVATE src tests)
target_link_libraries(hl2_rx_gain_during_tx_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_rx_gain_during_tx_test COMMAND hl2_rx_gain_during_tx_test)

# #4954: hamlib set_ant and a band-stack recall leave an independent TX output
# alone. Production CAT parser and recall, injected backend — no socket, nothing keyed.
add_executable(independent_tx_antenna_test tests/independent_tx_antenna_test.cpp)
target_include_directories(independent_tx_antenna_test PRIVATE src tests)
target_link_libraries(independent_tx_antenna_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME independent_tx_antenna_test COMMAND independent_tx_antenna_test)

# #6105: RIT/XIT cross the seam with the slice id; the Flex command text is
# unchanged. Injected recording backend — no socket, nothing keyed.
add_executable(slice_rit_xit_seam_test tests/slice_rit_xit_seam_test.cpp)
target_include_directories(slice_rit_xit_seam_test PRIVATE src tests)
target_link_libraries(slice_rit_xit_seam_test PRIVATE aethercore Qt6::Core)
add_test(NAME slice_rit_xit_seam_test COMMAND slice_rit_xit_seam_test)

# #6052: a late transmit block must not become keyed zeros in mid-over. Drives
# MetisClient's TX IQ queue in virtual time (EP2 samples) — no socket, no clock.
add_executable(hl2_tx_queue_jitter_test tests/hl2_tx_queue_jitter_test.cpp)
target_include_directories(hl2_tx_queue_jitter_test PRIVATE src tests)
target_link_libraries(hl2_tx_queue_jitter_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_tx_queue_jitter_test COMMAND hl2_tx_queue_jitter_test)

# #5497: the unkey unmute waits for the radio's T/R, and the MOX-off is queued
# ahead of it. An ordering test with a clock in it — no WDSP, no socket.
add_executable(hl2_unkey_hold_test tests/hl2_unkey_hold_test.cpp)
target_include_directories(hl2_unkey_hold_test PRIVATE src)
target_link_libraries(hl2_unkey_hold_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_unkey_hold_test COMMAND hl2_unkey_hold_test)

# #5998: the HL2's own PTT/key input mutes receive and shows transmit, and a
# fresh press after a seen release keys the host through RadioModel's gated
# producer path. A PTT held at stream start, after silence or a restart, or
# carried by a rewound or duplicate EP6 packet, keys nothing. Socket-free; EP6
# status frames and receiver-count restarts use the backend's own MetisClient
# with injected sinks. Two legs wait out the 2 s silence timeout.
add_executable(hl2_hardware_ptt_state_test tests/hl2_hardware_ptt_state_test.cpp)
target_include_directories(hl2_hardware_ptt_state_test PRIVATE src tests)
target_link_libraries(hl2_hardware_ptt_state_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_hardware_ptt_state_test COMMAND hl2_hardware_ptt_state_test)
set_tests_properties(hl2_hardware_ptt_state_test PROPERTIES TIMEOUT 60)

# HL2 RQST/ACK state machine — pure
# policy, standalone (no Qt, no socket, no radio). The clock is EP6 frames.
add_executable(hl2_rqst_ack_test
    tests/hl2_rqst_ack_test.cpp
    src/core/backends/hl2/Hl2ControlRequest.cpp
    src/core/backends/hl2/MetisProtocol.cpp)
target_include_directories(hl2_rqst_ack_test PRIVATE src)
add_test(NAME hl2_rqst_ack_test COMMAND hl2_rqst_ack_test)

# RQST/ACK where it meets the wire — socket-free, on MetisClient's own packet
# builder and its EP6 response path.
add_executable(hl2_rqst_ack_client_test tests/hl2_rqst_ack_client_test.cpp)
target_include_directories(hl2_rqst_ack_client_test PRIVATE src tests)
target_link_libraries(hl2_rqst_ack_client_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_rqst_ack_client_test COMMAND hl2_rqst_ack_client_test)

# HL2 `ioboard.status` verb — socket-free, from Hl2Backend through its own
# MetisClient's request and response path and back to extensionResult.
add_executable(hl2_io_board_status_test tests/hl2_io_board_status_test.cpp)
target_include_directories(hl2_io_board_status_test PRIVATE src tests)
target_link_libraries(hl2_io_board_status_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_io_board_status_test COMMAND hl2_io_board_status_test)

# HL2 band filter / EP2 frame composition — socket-free, on MetisClient's own
# packet builder. A band change must not leave two disagreeing config banks in
# one frame (#4579).
add_executable(hl2_band_filter_frame_test tests/hl2_band_filter_frame_test.cpp)
target_include_directories(hl2_band_filter_frame_test PRIVATE src)
target_link_libraries(hl2_band_filter_frame_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_band_filter_frame_test COMMAND hl2_band_filter_frame_test)

# HL2 wideband bandscope ingest — EP4 and EP6 accounted separately on one
# socket. Binds nothing: recorded datagrams go straight into MetisClient's
# drain path through the MetisClientTestAccess friend seam.
# Its section 8 carries the same claim up to the IRadioBackend seam — the
# health rows and the bandscope.enable verb on a default-constructed
# Hl2Backend, which needs no socket because m_connected is the only thing a
# peer buys. The positive path is certified against hardware, not faked here.
add_executable(hl2_ep4_ingest_test tests/hl2_ep4_ingest_test.cpp)
target_include_directories(hl2_ep4_ingest_test PRIVATE src tests)
target_link_libraries(hl2_ep4_ingest_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_ep4_ingest_test COMMAND hl2_ep4_ingest_test)

# HL2 forward power, the window maximum through MetisClient's receive loop --
# the WIRING of ForwardPowerWindow, whose leaf rule hl2_metis_protocol_test
# owns. Socket-free: synthetic EP6 datagrams go in through the
# MetisClientTestAccess seam, and the 100 ms emit clock is restarted or
# invalidated by hand rather than waited on.
add_executable(hl2_fwd_window_wiring_test tests/hl2_fwd_window_wiring_test.cpp)
target_include_directories(hl2_fwd_window_wiring_test PRIVATE src)
target_link_libraries(hl2_fwd_window_wiring_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_fwd_window_wiring_test COMMAND hl2_fwd_window_wiring_test)
set_tests_properties(hl2_fwd_window_wiring_test PROPERTIES TIMEOUT 15)

# HL2 wideband bandscope duty-cycle gate — the four-state machine, its guard
# timer and the transmit interlocks. Socket-free and event-loop-free: recorded
# enable/disable cycles go in through the same MetisClientTestAccess seam and
# both timers are fired by hand. Qt6::Test is for QSignalSpy, which is how
# "one block per arming cycle, never one per packet" is asserted.
add_executable(hl2_ep4_gate_test tests/hl2_ep4_gate_test.cpp)
target_include_directories(hl2_ep4_gate_test PRIVATE src tests)
target_link_libraries(hl2_ep4_gate_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME hl2_ep4_gate_test COMMAND hl2_ep4_gate_test)

# The two contracts BandscopeDialog borrows from ClientEqFftAnalyzer: reset()
# followed by update() reports the transform unsmoothed, and the absolute dB
# scale is what the window thinks it is (the analyzer's own bins are 6.02 dB
# low; coherentGainCorrectionDb() is the inverse the window applies). Same
# shape as the parser targets above — compiles the analyzer directly, no Qt,
# no aethercore, no widget, no radio.
add_executable(bandscope_analyzer_test
    tests/bandscope_analyzer_test.cpp
    src/gui/ClientEqFftAnalyzer.cpp)
target_include_directories(bandscope_analyzer_test PRIVATE src)
add_test(NAME bandscope_analyzer_test COMMAND bandscope_analyzer_test)

# BandscopeTrace's paint path and the dialog's production frame conversion,
# executed offscreen with isolated settings. Links the dialog's TU (which holds
# both classes) plus PersistentDialog and the analyzer; no radio, no sockets.
add_executable(bandscope_trace_render_test
    tests/bandscope_trace_render_test.cpp
    src/gui/BandscopeDialog.cpp
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    src/gui/ClientEqFftAnalyzer.cpp
)
target_include_directories(bandscope_trace_render_test PRIVATE src tests)
target_link_libraries(bandscope_trace_render_test PRIVATE
    aethercore Qt6::Core Qt6::Widgets Qt6::Test)
set_target_properties(bandscope_trace_render_test PROPERTIES AUTOMOC ON)
add_test(NAME bandscope_trace_render_test COMMAND bandscope_trace_render_test)
set_tests_properties(bandscope_trace_render_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The wideband converter view capability, and the verb its record names.
# Socket-free: constructs an Hl2Backend, never connects it, and asserts that
# the advertised verb reaches the branch that implements it rather than the
# unknown-verb fallthrough. Needs aethercore and Qt because Hl2Backend does.
add_executable(wideband_converter_view_test tests/wideband_converter_view_test.cpp)
target_include_directories(wideband_converter_view_test PRIVATE src)
target_link_libraries(wideband_converter_view_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME wideband_converter_view_test COMMAND wideband_converter_view_test)

# Termination signals release the radio for any family (#7163): forked children
# report over a pipe; the HL2 is armed on a pipe fd, never fired. No sockets.
if(NOT WIN32)
    add_executable(fatal_signal_release_test tests/fatal_signal_release_test.cpp)
    target_include_directories(fatal_signal_release_test PRIVATE src)
    target_link_libraries(fatal_signal_release_test PRIVATE aethercore Qt6::Core Qt6::Network)
    add_test(NAME fatal_signal_release_test COMMAND fatal_signal_release_test)
    set_tests_properties(fatal_signal_release_test PROPERTIES TIMEOUT 60)
endif()

# HL2 emergency stop (#4581): arm/disarm/fire, and a re-arm racing a fire.
# SOCKETS: three UDP sockets on 127.0.0.1 (kernel-chosen ports): two sinks for
# our own sendto() and the armed sender. No fake radio. No bind/descriptor: 77.
add_executable(hl2_emergency_stop_test tests/hl2_emergency_stop_test.cpp)
target_include_directories(hl2_emergency_stop_test PRIVATE src)
target_link_libraries(hl2_emergency_stop_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_emergency_stop_test COMMAND hl2_emergency_stop_test)
set_tests_properties(hl2_emergency_stop_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)

add_executable(hl2_dbref_test tests/hl2_dbref_test.cpp)
target_include_directories(hl2_dbref_test PRIVATE src)
add_test(NAME hl2_dbref_test COMMAND hl2_dbref_test)

add_executable(radiomodel_dax_null_test tests/radiomodel_dax_null_test.cpp)
target_include_directories(radiomodel_dax_null_test PRIVATE src)
target_link_libraries(radiomodel_dax_null_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME radiomodel_dax_null_test COMMAND radiomodel_dax_null_test)

add_executable(dbm_range_plausibility_test tests/dbm_range_plausibility_test.cpp)
target_include_directories(dbm_range_plausibility_test PRIVATE src)
target_link_libraries(dbm_range_plausibility_test PRIVATE Qt6::Core)
add_test(NAME dbm_range_plausibility_test COMMAND dbm_range_plausibility_test)

# The auto-floor gate: its truth table, plus each family's declaration read off
# a real backend instance. Links aethercore for the backends; the RTL row is
# compiled only when AETHER_BACKEND_RTL is defined, same condition as the
# backend itself. Qt6::Network because RtlSdrBackend's discovery path needs it.
add_executable(noise_floor_auto_adjust_gate_test
    tests/noise_floor_auto_adjust_gate_test.cpp)
# PRIVATE src tests: the target needs tests/ for TestSettingsProfile.h, which
# keeps the backends' construction-time AppSettings reads off the operator's
# live store (aethersdr-agent, #5726).
target_include_directories(noise_floor_auto_adjust_gate_test PRIVATE src tests)
target_link_libraries(noise_floor_auto_adjust_gate_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME noise_floor_auto_adjust_gate_test
         COMMAND noise_floor_auto_adjust_gate_test)

add_executable(radiomodel_pan_range_null_test tests/radiomodel_pan_range_null_test.cpp)
target_include_directories(radiomodel_pan_range_null_test PRIVATE src)
target_link_libraries(radiomodel_pan_range_null_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME radiomodel_pan_range_null_test COMMAND radiomodel_pan_range_null_test)


# Checker regression tests are socket-free and run when Python is available.
find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME check_a11y_test
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_a11y_test.py)
    add_test(NAME check_command_plane_test
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_command_plane_test.py)
endif()

# #5262 M3a: the three-state control doctrine as a mechanism. Pins the two
# behaviours the per-site setVisible() plumbing got wrong — registration applies
# immediately, and an unavailable control is dimmed with an announced reason.
# The registry is src/gui/ code — it uses QWidget, so it cannot live in
# aethercore without breaking the engine boundary. Compiled directly into the
# test, the way every other gui-widget test in this file does it.
add_executable(meter_applet_supply_availability_test
    tests/meter_applet_supply_availability_test.cpp
    src/gui/MeterApplet.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_resources>)
target_include_directories(meter_applet_supply_availability_test PRIVATE src)
target_link_libraries(meter_applet_supply_availability_test PRIVATE aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
set_target_properties(meter_applet_supply_availability_test PROPERTIES AUTOMOC ON)
target_compile_definitions(meter_applet_supply_availability_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME meter_applet_supply_availability_test COMMAND meter_applet_supply_availability_test)
set_tests_properties(meter_applet_supply_availability_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(control_availability_registry_test
    tests/control_availability_registry_test.cpp
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_resources>)
target_include_directories(control_availability_registry_test PRIVATE src)
target_link_libraries(control_availability_registry_test PRIVATE aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
set_target_properties(control_availability_registry_test PROPERTIES AUTOMOC ON)
add_test(NAME control_availability_registry_test COMMAND control_availability_registry_test)
set_tests_properties(control_availability_registry_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Default CTest is socket-free. Manual --bridge-proof binds the production
# agent automation bridge local socket, with injected capabilities and no radio.
# DAX IQ rate requests and applet restore (#6437).
add_executable(dax_iq_rate_limits_test
    tests/dax_iq_rate_limits_test.cpp
    src/gui/DaxIqApplet.cpp
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_resources>)
target_include_directories(dax_iq_rate_limits_test PRIVATE src tests)
target_link_libraries(dax_iq_rate_limits_test PRIVATE aethercore Qt6::Widgets Qt6::Test)
add_test(NAME dax_iq_rate_limits_test COMMAND dax_iq_rate_limits_test)
set_tests_properties(dax_iq_rate_limits_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# #5262 M1: family-specific verbs gate on the declared extension namespace, not
# on the family string. Socket-free.
add_executable(extension_namespace_gate_test tests/extension_namespace_gate_test.cpp)
target_include_directories(extension_namespace_gate_test PRIVATE src)
target_link_libraries(extension_namespace_gate_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME extension_namespace_gate_test COMMAND extension_namespace_gate_test)

# Health that survives disconnection is gated on a DECLARATION, not on a family
# string (#5554 §2.8 retires the matching dynamic_cast). The first check
# is the load-bearing one: a self-registering TU that nothing references can be
# dropped from a static archive silently, and the feature then does not exist.
# Socket-free, and it binds nothing: the model-level section injects the
# transport, re-declaring the hl2 family with a recording double that owns no
# socket. It did NOT hold before -- aiming the real source ran a synchronous
# chain down to Hl2TelemetryPoller::applyCadence(), which bound a UDP socket and
# wrote a discovery datagram (ten9876, #5642).
add_executable(offline_health_registry_test tests/offline_health_registry_test.cpp)
target_include_directories(offline_health_registry_test PRIVATE src)
target_link_libraries(offline_health_registry_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME offline_health_registry_test COMMAND offline_health_registry_test)

# #5594 item 3: the capacity a Flex declares in discovery (max_slices /
# max_panadapters), and that it is never confused with the adjacent
# available_* availability keys. Socket-free.

add_executable(radio_capacity_declaration_test tests/radio_capacity_declaration_test.cpp)
target_include_directories(radio_capacity_declaration_test PRIVATE src)
target_link_libraries(radio_capacity_declaration_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME radio_capacity_declaration_test COMMAND radio_capacity_declaration_test)

# RadioModel passes the power amplifier's handle to MeterModel, so only that
# amplifier's AMP meters reach the PGXL panel.
add_executable(radiomodel_amp_meter_routing_test tests/radiomodel_amp_meter_routing_test.cpp)
target_include_directories(radiomodel_amp_meter_routing_test PRIVATE src)
target_link_libraries(radiomodel_amp_meter_routing_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME radiomodel_amp_meter_routing_test COMMAND radiomodel_amp_meter_routing_test)

add_executable(radiomodel_tx_filter_loss_test tests/radiomodel_tx_filter_loss_test.cpp)
target_include_directories(radiomodel_tx_filter_loss_test PRIVATE src tests)
target_compile_definitions(radiomodel_tx_filter_loss_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(radiomodel_tx_filter_loss_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME radiomodel_tx_filter_loss_test COMMAND radiomodel_tx_filter_loss_test)

add_executable(radiomodel_tnf_removal_status_test tests/radiomodel_tnf_removal_status_test.cpp)
target_include_directories(radiomodel_tnf_removal_status_test PRIVATE src)
target_link_libraries(radiomodel_tnf_removal_status_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME radiomodel_tnf_removal_status_test COMMAND radiomodel_tnf_removal_status_test)

# CAT/rigctld retune policy (#4497). The pan recenter is radio-side and the only
# lever is the autopan=0 flag on "slice tune", which the CAT integration suites
# cannot observe — reverting the recenter arm leaves all three of them green. So
# the in-span predicate, the seam's rejections, and the fact that an out-of-span
# target really reaches tuneAndRecenter are pinned here instead.
add_executable(cat_tune_policy_test tests/cat_tune_policy_test.cpp)
target_include_directories(cat_tune_policy_test PRIVATE src)
target_link_libraries(cat_tune_policy_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME cat_tune_policy_test COMMAND cat_tune_policy_test)

add_executable(otrsp_protocol_test tests/otrsp_protocol_test.cpp)
target_include_directories(otrsp_protocol_test PRIVATE src tests)
target_link_libraries(otrsp_protocol_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME otrsp_protocol_test COMMAND otrsp_protocol_test)

# Our CAT server is the subject: binds ephemeral TCP ports and, on Unix, a PTY.
# No external radio or synthetic firmware peer is used.
add_executable(otrsp_port_test tests/otrsp_port_test.cpp)
target_include_directories(otrsp_port_test PRIVATE src tests)
target_link_libraries(otrsp_port_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME otrsp_port_test COMMAND otrsp_port_test)
set_tests_properties(otrsp_port_test PROPERTIES SKIP_RETURN_CODE 77)

# Our CAT server is the subject: binds an ephemeral TCP port on every interface
# and connects loopback clients. No radio or synthetic firmware peer is used.
add_executable(cat_input_limits_test tests/cat_input_limits_test.cpp)
target_include_directories(cat_input_limits_test PRIVATE src tests)
target_link_libraries(cat_input_limits_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME cat_input_limits_test COMMAND cat_input_limits_test)
set_tests_properties(cat_input_limits_test PROPERTIES SKIP_RETURN_CODE 77)

add_executable(otrsp_applet_test tests/otrsp_applet_test.cpp src/gui/CatControlApplet.cpp)
target_include_directories(otrsp_applet_test PRIVATE src tests)
target_link_libraries(otrsp_applet_test PRIVATE aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME otrsp_applet_test COMMAND otrsp_applet_test)
set_tests_properties(otrsp_applet_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# RadioModel audio-mute model-state contract (#4771).
add_executable(radiomodel_audio_mute_test tests/radiomodel_audio_mute_test.cpp)
target_include_directories(radiomodel_audio_mute_test PRIVATE src)
target_link_libraries(radiomodel_audio_mute_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME radiomodel_audio_mute_test COMMAND radiomodel_audio_mute_test)

# TGXL autotune vs operator TX timer orderings (#6458).
add_executable(radiomodel_tgxl_tune_timer_test tests/radiomodel_tgxl_tune_timer_test.cpp)
target_include_directories(radiomodel_tgxl_tune_timer_test PRIVATE src)
target_link_libraries(radiomodel_tgxl_tune_timer_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME radiomodel_tgxl_tune_timer_test COMMAND radiomodel_tgxl_tune_timer_test)

add_executable(demo_backend_swap_test tests/demo_backend_swap_test.cpp)
target_include_directories(demo_backend_swap_test PRIVATE src)
target_link_libraries(demo_backend_swap_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME demo_backend_swap_test COMMAND demo_backend_swap_test)

# IRadioBackend threading contract (IRadioBackend.h "THREADING AND LIFETIME
# CONTRACT"). Socket-free: the simulator standalone plus every family through
# the production factory, constructed and torn down, never dialed.
add_executable(backend_seam_affinity_test tests/backend_seam_affinity_test.cpp)
target_include_directories(backend_seam_affinity_test PRIVATE src tests)
target_link_libraries(backend_seam_affinity_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME backend_seam_affinity_test COMMAND backend_seam_affinity_test)

# #5678 row 2.5: every IRadioBackend signal has a consumer once RadioModel
# has wired each family — no seam outlet emits into nothing. Socket-free.
add_executable(backend_seam_consumer_test tests/backend_seam_consumer_test.cpp)
target_include_directories(backend_seam_consumer_test PRIVATE src tests)
target_link_libraries(backend_seam_consumer_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME backend_seam_consumer_test COMMAND backend_seam_consumer_test)

add_executable(backend_family_switch_test tests/backend_family_switch_test.cpp)
target_include_directories(backend_family_switch_test PRIVATE src tests)
target_link_libraries(backend_family_switch_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME backend_family_switch_test COMMAND backend_family_switch_test)

# The remote-engine backend's socket-free pieces (aetherd-remote-backend.md §2):
# the client bucket and its size, latest-wins per resource and method, the
# resource -> seam mapping, and the ws:// WireGuard admission check.
add_executable(aetherd_remote_engine_test tests/aetherd_remote_engine_test.cpp)
target_include_directories(aetherd_remote_engine_test PRIVATE src)
target_link_libraries(aetherd_remote_engine_test PRIVATE aethercore Qt6::Core)
add_test(NAME aetherd_remote_engine_test COMMAND aetherd_remote_engine_test)

add_executable(demo_applet_tooltip_test
    tests/demo_applet_tooltip_test.cpp
    src/gui/DemoApplet.cpp
)
target_include_directories(demo_applet_tooltip_test PRIVATE src)
target_link_libraries(demo_applet_tooltip_test PRIVATE aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
add_test(NAME demo_applet_tooltip_test COMMAND demo_applet_tooltip_test)
set_tests_properties(demo_applet_tooltip_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# IcomCIV settings + credentials. The load-bearing check is the SECURITY one:
# the Icom network password must never reach the settings database. Own process
# because AppSettings is a process-wide singleton.
add_executable(icom_settings_test tests/icom_settings_test.cpp)
target_include_directories(icom_settings_test PRIVATE src tests)
target_link_libraries(icom_settings_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME icom_settings_test COMMAND icom_settings_test)

# One real IcomCredentials implementation with an injected, in-memory QtKeychain
# job. Proves concurrent startup callers share one OS credential read without
# touching a keychain, socket or radio.
add_executable(icom_credentials_singleflight_test
    tests/icom_credentials_singleflight_test.cpp
    tests/fakes/qt6keychain/keychain.h
    src/core/backends/icom/IcomCredentials.cpp
)
target_include_directories(icom_credentials_singleflight_test BEFORE PRIVATE
    tests/fakes src)
target_compile_definitions(icom_credentials_singleflight_test PRIVATE HAVE_KEYCHAIN)
target_link_libraries(icom_credentials_singleflight_test PRIVATE Qt6::Core)
set_target_properties(icom_credentials_singleflight_test PROPERTIES AUTOMOC ON)
add_test(NAME icom_credentials_singleflight_test
         COMMAND icom_credentials_singleflight_test)
set_tests_properties(icom_credentials_singleflight_test PROPERTIES TIMEOUT 10)

# ANAN-G2 settings ("Anan" root key, Principle V). Own process because
# AppSettings is a process-wide singleton, same reasoning as icom_settings_test.
add_executable(anan_settings_test tests/anan_settings_test.cpp)
target_include_directories(anan_settings_test PRIVATE src tests)
target_link_libraries(anan_settings_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME anan_settings_test COMMAND anan_settings_test)

# IcomCIV backend selection — proves family="icom" reaches IcomCivBackend
# through RadioModel's real swap path. Without this, every layer below can be
# green while nothing in the application can construct it.
add_executable(icom_family_test tests/icom_family_test.cpp)
target_include_directories(icom_family_test PRIVATE src)
target_link_libraries(icom_family_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME icom_family_test COMMAND icom_family_test)

# Socket-free shared dimension routing: real family declarations, Flex encoder,
# native analyzer dispatch, fixed-geometry local result, and the GUI call site.
add_executable(pan_dimension_routing_test tests/pan_dimension_routing_test.cpp)
target_include_directories(pan_dimension_routing_test PRIVATE src tests)
target_compile_definitions(pan_dimension_routing_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(pan_dimension_routing_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME pan_dimension_routing_test COMMAND pan_dimension_routing_test)

# A panadapter display control the client applied itself raises no drop
# notice: WtrFall Gain, Black Level, Clone to all Pans and Reset display
# defaults on an injected backend carrying each real backend's capabilities()
# (executed), the wire text with a command sink on an unopened RadioConnection
# (executed), and the four MainWindow sites read as text. No sockets, no radio.
add_executable(pan_display_drop_notice_test tests/pan_display_drop_notice_test.cpp)
target_include_directories(pan_display_drop_notice_test PRIVATE src tests)
target_compile_definitions(pan_display_drop_notice_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(pan_display_drop_notice_test PRIVATE
    aethercore Qt6::Core Qt6::Network)
add_test(NAME pan_display_drop_notice_test COMMAND pan_display_drop_notice_test)

add_executable(hl2_family_transition_test tests/hl2_family_transition_test.cpp)
target_include_directories(hl2_family_transition_test PRIVATE src)
target_link_libraries(hl2_family_transition_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME hl2_family_transition_test COMMAND hl2_family_transition_test)

# Capability-gated UI surfaces (hasProfiles / hasDaxStreams / hasExtendedDsp):
# every backend declares each flag explicitly, the RadioModel relay fires on
# both connection edges, and the `!connected || caps.hasX` rule the GUI applies
# restores the permissive value on disconnect.

# Radio Setup owns a persistent widget tree. Capability/session transitions must
# refresh DHCP/static presentation without unrelated GPS/oscillator updates
# cancelling an operator's pending Apply action. Socket-free Qt widget test.
add_executable(radio_setup_ip_config_presentation_test
    tests/radio_setup_ip_config_presentation_test.cpp)
target_include_directories(radio_setup_ip_config_presentation_test PRIVATE src)
target_link_libraries(radio_setup_ip_config_presentation_test PRIVATE Qt6::Core Qt6::Widgets)
add_test(NAME radio_setup_ip_config_presentation_test
    COMMAND radio_setup_ip_config_presentation_test)
set_tests_properties(radio_setup_ip_config_presentation_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# RadioStateMemory + the radio-scoped feature-document store (RFC #4603 PR 2):
# capability-shaped engagement (empty domains ⇒ inert), per-domain gating on
# load AND store, per-radio isolation, family-wide fallback, schema tolerance.
# Socket-free RTL persistence/identity foundation; no librtlsdr or live backend.
add_executable(rtl_slice_settings_test tests/rtl_slice_settings_test.cpp)
target_include_directories(rtl_slice_settings_test PRIVATE src tests)
target_link_libraries(rtl_slice_settings_test PRIVATE aethercore Qt6::Core)
add_test(NAME rtl_slice_settings_test COMMAND rtl_slice_settings_test)

# Exact-device controls, without hardware or transport.
# Production settings widget through an injected extension seam; no socket/device.
add_executable(rtl_receiver_settings_widget_test
    tests/rtl_receiver_settings_widget_test.cpp
    $<TARGET_OBJECTS:aether_test_rtl_receiver_settings_widget>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>)
target_include_directories(rtl_receiver_settings_widget_test PRIVATE src tests)
target_link_libraries(rtl_receiver_settings_widget_test PRIVATE aetherdesktop_support Qt6::Widgets)
add_test(NAME rtl_receiver_settings_widget_test COMMAND rtl_receiver_settings_widget_test)
set_tests_properties(rtl_receiver_settings_widget_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Socket-free numerical IQ correction: real samples, no radio peer.
add_executable(rtl_dc_blocker_test tests/rtl_dc_blocker_test.cpp)
target_include_directories(rtl_dc_blocker_test PRIVATE src)
add_test(NAME rtl_dc_blocker_test COMMAND rtl_dc_blocker_test)

add_executable(rtl_device_settings_test tests/rtl_device_settings_test.cpp)
target_include_directories(rtl_device_settings_test PRIVATE src tests)
target_link_libraries(rtl_device_settings_test PRIVATE aethercore Qt6::Core)
add_test(NAME rtl_device_settings_test COMMAND rtl_device_settings_test)

# "Show TX in Waterfall" as a client flag where the backend declares the client
# its owner. Socket-free: a real RadioModel on each real backend, built but never
# connected, the bridge verb through handleLine, the real settings store in a
# TestSettingsProfile. Qt6::Widgets for AutomationServer.
add_executable(show_tx_in_waterfall_client_flag_test
    tests/show_tx_in_waterfall_client_flag_test.cpp)
target_include_directories(show_tx_in_waterfall_client_flag_test PRIVATE src tests)
target_link_libraries(show_tx_in_waterfall_client_flag_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Widgets)
add_test(NAME show_tx_in_waterfall_client_flag_test
         COMMAND show_tx_in_waterfall_client_flag_test)

add_executable(radio_state_memory_test tests/radio_state_memory_test.cpp)
target_include_directories(radio_state_memory_test PRIVATE src tests)
target_link_libraries(radio_state_memory_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(radio_state_memory_test PROPERTIES AUTOMOC ON)
add_test(NAME radio_state_memory_test COMMAND radio_state_memory_test)

# HL2 state restore/capture (RFC #4603 PR 3): band-key table, the
# applyRestoredState validation boundary, restored-rate/LNA connect seeding,
# param precedence, and the capture snapshot round-trip. Hardware-path
# validation happens on nigelfenton's bench.
add_executable(hl2_state_restore_test tests/hl2_state_restore_test.cpp)
target_include_directories(hl2_state_restore_test PRIVATE src tests)
target_link_libraries(hl2_state_restore_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(hl2_state_restore_test PROPERTIES AUTOMOC ON)
add_test(NAME hl2_state_restore_test COMMAND hl2_state_restore_test)

# BandStack fold-in (RFC #4603 PR 4): per-radio feature documents,
# write-through mutations, lazy per-radio legacy import with side-file
# retirement, panel prefs in AppSettings.
add_executable(bandstack_scoped_test tests/bandstack_scoped_test.cpp)
target_include_directories(bandstack_scoped_test PRIVATE src tests)
target_link_libraries(bandstack_scoped_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(bandstack_scoped_test PROPERTIES AUTOMOC ON)
add_test(NAME bandstack_scoped_test COMMAND bandstack_scoped_test)

# TCI signaling on a backend with neither a Flex command plane nor a DAX data
# plane (HL2) — the seam WSJT-X rides. Links WebSockets so the TciServer half of
# the file compiles wherever HAVE_WEBSOCKETS is set for aethercore.
add_executable(hl2_tci_signaling_test tests/hl2_tci_signaling_test.cpp)
target_include_directories(hl2_tci_signaling_test PRIVATE src tests)
target_link_libraries(hl2_tci_signaling_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Test
)
if(Qt6WebSockets_FOUND)
    target_link_libraries(hl2_tci_signaling_test PRIVATE Qt6::WebSockets)
endif()
set_target_properties(hl2_tci_signaling_test PROPERTIES AUTOMOC ON)
add_test(NAME hl2_tci_signaling_test COMMAND hl2_tci_signaling_test)

# #7063 — a backend-suppressed meter is INCONCLUSIVE naming its gate, never
# "defined but never fed". Guards the band between MeterModel's consumer floor
# and a producer's own (much higher) gate, where radiocert condemned a healthy
# TX:SWR and recommended deleting it.
add_executable(radiocert_gated_meter_test tests/radiocert_gated_meter_test.cpp)
target_include_directories(radiocert_gated_meter_test PRIVATE src tests)
target_link_libraries(radiocert_gated_meter_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
set_target_properties(radiocert_gated_meter_test PROPERTIES AUTOMOC ON)
add_test(NAME radiocert_gated_meter_test COMMAND radiocert_gated_meter_test)

# radiocert tune proof pipeline (#7449 and cross-radio mode/passband/squelch/
# protocol contracts): socket-free behavioral checks for stageModeMap,
# stagePassbandTuning, stageSquelchModeConsistency, stageModeContractAudit,
# and all-Icom-model bidirectional CI-V wire round-trips.
add_executable(radiocert_tune_proof_test tests/radiocert_tune_proof_test.cpp)
target_include_directories(radiocert_tune_proof_test PRIVATE src tests)
target_link_libraries(radiocert_tune_proof_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
set_target_properties(radiocert_tune_proof_test PROPERTIES AUTOMOC ON)
add_test(NAME radiocert_tune_proof_test COMMAND radiocert_tune_proof_test)

# #7083, #7084 — radiocert does not report a reading it never took: a refused or
# silent audio capture is INCONCLUSIVE, and a stale or refused-key meter value
# is null, never judged. Socket-free, never keys; the audio stages spin ~15 s.
add_executable(radiocert_unmeasured_test tests/radiocert_unmeasured_test.cpp)
target_include_directories(radiocert_unmeasured_test PRIVATE src tests)
target_link_libraries(radiocert_unmeasured_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
set_target_properties(radiocert_unmeasured_test PROPERTIES AUTOMOC ON)
add_test(NAME radiocert_unmeasured_test COMMAND radiocert_unmeasured_test)
set_tests_properties(radiocert_unmeasured_test PROPERTIES TIMEOUT 90)

# #7702 — repeater duplex left on a VFO-wide-duplex radio (Icom) moves the TX
# frequency outside FM: the amp/tuner follow offset, and radiocert's
# simplex-for-the-run guard. Socket-free, never keys.
add_executable(repeater_duplex_all_modes_test tests/repeater_duplex_all_modes_test.cpp)
target_include_directories(repeater_duplex_all_modes_test PRIVATE src tests)
target_link_libraries(repeater_duplex_all_modes_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME repeater_duplex_all_modes_test COMMAND repeater_duplex_all_modes_test)

# The saved PC mic gain never attenuates a host-modulating radio and comes back
# on a family that uses it. Socket-free, never keys; radiocert's two gain stages
# spin for a few seconds.
add_executable(pc_mic_gain_host_modulation_test tests/pc_mic_gain_host_modulation_test.cpp)
target_include_directories(pc_mic_gain_host_modulation_test PRIVATE src tests)
target_compile_definitions(pc_mic_gain_host_modulation_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(pc_mic_gain_host_modulation_test PRIVATE aethercore Qt6::Core)
add_test(NAME pc_mic_gain_host_modulation_test COMMAND pc_mic_gain_host_modulation_test)
set_tests_properties(pc_mic_gain_host_modulation_test PROPERTIES TIMEOUT 90)

# aetherd RFC 2.3 — MeterModel touchpoint: meter-status wire decode.
add_executable(aetherd_meter_decode_test tests/aetherd_meter_decode_test.cpp)
target_include_directories(aetherd_meter_decode_test PRIVATE src)
target_link_libraries(aetherd_meter_decode_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(aetherd_meter_decode_test PROPERTIES AUTOMOC ON)
add_test(NAME aetherd_meter_decode_test COMMAND aetherd_meter_decode_test)

# aetherd RFC 2.3 — SliceModel touchpoint: slice-status wire → canonical decode.
add_executable(aetherd_slice_decode_test tests/aetherd_slice_decode_test.cpp)
target_include_directories(aetherd_slice_decode_test PRIVATE src)
target_link_libraries(aetherd_slice_decode_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(aetherd_slice_decode_test PROPERTIES AUTOMOC ON)
add_test(NAME aetherd_slice_decode_test COMMAND aetherd_slice_decode_test)

# aetherd RFC 2.3 — TransmitModel touchpoint: transmit-family wire → typed delta.
add_executable(aetherd_transmit_decode_test tests/aetherd_transmit_decode_test.cpp)
target_include_directories(aetherd_transmit_decode_test PRIVATE src)
target_link_libraries(aetherd_transmit_decode_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(aetherd_transmit_decode_test PROPERTIES AUTOMOC ON)
add_test(NAME aetherd_transmit_decode_test COMMAND aetherd_transmit_decode_test)

# aetherd RFC 2.3 (RadioModel residual): radio-global wire → typed delta.
add_executable(flex_radio_observation_test tests/flex_radio_observation_test.cpp)
target_include_directories(flex_radio_observation_test PRIVATE src tests)
target_link_libraries(flex_radio_observation_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME flex_radio_observation_test COMMAND flex_radio_observation_test)

add_executable(aetherd_radio_decode_test tests/aetherd_radio_decode_test.cpp)
target_include_directories(aetherd_radio_decode_test PRIVATE src)
target_link_libraries(aetherd_radio_decode_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(aetherd_radio_decode_test PROPERTIES AUTOMOC ON)
add_test(NAME aetherd_radio_decode_test COMMAND aetherd_radio_decode_test)

# Socket-free: FlexLib GPS fix tokens, partial deltas, session reset and
# generation-fenced old-backend delivery through the production model binding.
add_executable(gps_fix_state_test tests/gps_fix_state_test.cpp)
target_include_directories(gps_fix_state_test PRIVATE src tests)
target_link_libraries(gps_fix_state_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME gps_fix_state_test COMMAND gps_fix_state_test)

# Socket-free: the Flex status ingress session fence and wire order, with
# transports that are never opened, and RadioModel's production binding.
add_executable(flex_status_ingress_test tests/flex_status_ingress_test.cpp)
target_include_directories(flex_status_ingress_test PRIVATE src tests)
target_link_libraries(flex_status_ingress_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
set_target_properties(flex_status_ingress_test PROPERTIES AUTOMOC ON)
add_test(NAME flex_status_ingress_test COMMAND flex_status_ingress_test)

# Socket-free scaffolding for the FlexStatusIngress move: feeds a wire corpus
# (AETHER_INGRESS_CORPUS) below the socket through production processLine; skips without it.
# not registered: a characterization harness run by hand with -vs, not a regression test.
add_executable(flex_ingress_characterization_test tests/flex_ingress_characterization_test.cpp)
target_include_directories(flex_ingress_characterization_test PRIVATE src tests)
target_link_libraries(flex_ingress_characterization_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(flex_ingress_characterization_test PROPERTIES AUTOMOC ON)

add_executable(aetherd_residual_decode_test tests/aetherd_residual_decode_test.cpp)
target_include_directories(aetherd_residual_decode_test PRIVATE src)
target_link_libraries(aetherd_residual_decode_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(aetherd_residual_decode_test PROPERTIES AUTOMOC ON)
add_test(NAME aetherd_residual_decode_test COMMAND aetherd_residual_decode_test)

add_executable(location_address_resolver_test
    tests/location_address_resolver_test.cpp
)
target_include_directories(location_address_resolver_test PRIVATE src)
target_link_libraries(location_address_resolver_test PRIVATE
    aethercore Qt6::Core Qt6::Network
)
set_target_properties(location_address_resolver_test PROPERTIES AUTOMOC ON)
add_test(NAME location_address_resolver_test COMMAND location_address_resolver_test)

add_executable(display_presence_test tests/display_presence_test.cpp)
target_include_directories(display_presence_test PRIVATE src)
target_link_libraries(display_presence_test PRIVATE Qt6::Core)
add_test(NAME display_presence_test COMMAND display_presence_test)

add_executable(amp_model_test tests/amp_model_test.cpp)
target_include_directories(amp_model_test PRIVATE src)
target_link_libraries(amp_model_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(amp_model_test PROPERTIES AUTOMOC ON)
add_test(NAME amp_model_test COMMAND amp_model_test)

add_executable(wwv_decoder_test tests/wwv_decoder_test.cpp)
target_include_directories(wwv_decoder_test PRIVATE src)
target_link_libraries(wwv_decoder_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(wwv_decoder_test PROPERTIES AUTOMOC ON)
add_test(NAME wwv_decoder_test COMMAND wwv_decoder_test)

add_executable(wwvb_decoder_test tests/wwvb_decoder_test.cpp)
target_include_directories(wwvb_decoder_test PRIVATE src)
target_link_libraries(wwvb_decoder_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(wwvb_decoder_test PROPERTIES AUTOMOC ON)
add_test(NAME wwvb_decoder_test COMMAND wwvb_decoder_test)

add_executable(aetherclock_engine_test tests/aetherclock_engine_test.cpp)
target_include_directories(aetherclock_engine_test PRIVATE src)
target_link_libraries(aetherclock_engine_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(aetherclock_engine_test PROPERTIES AUTOMOC ON)
add_test(NAME aetherclock_engine_test COMMAND aetherclock_engine_test)

add_executable(wspr_beacon_test tests/wspr_beacon_test.cpp)
target_include_directories(wspr_beacon_test PRIVATE src)
target_link_libraries(wspr_beacon_test PRIVATE aethercore Qt6::Core)
add_test(NAME wspr_beacon_test COMMAND wspr_beacon_test)

add_executable(automation_tx_watchdog_test
    tests/automation_tx_watchdog_test.cpp
)
target_include_directories(automation_tx_watchdog_test PRIVATE src)
target_link_libraries(automation_tx_watchdog_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Widgets
)
add_test(NAME automation_tx_watchdog_test COMMAND automation_tx_watchdog_test)

add_executable(automation_rn2_probe_test
    tests/automation_rn2_probe_test.cpp
)
target_include_directories(automation_rn2_probe_test PRIVATE src)
target_link_libraries(automation_rn2_probe_test PRIVATE
    aethercore Qt6::Core Qt6::Network
)
add_test(NAME automation_rn2_probe_test COMMAND automation_rn2_probe_test)

# #5687 follow-up: the probe's mode table and its `all` sweep must include NNR.
add_executable(automation_nnr_probe_test
    tests/automation_nnr_probe_test.cpp
)
target_include_directories(automation_nnr_probe_test PRIVATE src)
target_link_libraries(automation_nnr_probe_test PRIVATE
    aethercore Qt6::Core Qt6::Network
)
add_test(NAME automation_nnr_probe_test COMMAND automation_nnr_probe_test)

add_executable(aetherclock_model_test tests/aetherclock_model_test.cpp)
target_include_directories(aetherclock_model_test PRIVATE src)
target_link_libraries(aetherclock_model_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(aetherclock_model_test PROPERTIES AUTOMOC ON)
add_test(NAME aetherclock_model_test COMMAND aetherclock_model_test)

add_executable(aetherd_amp_decode_test tests/aetherd_amp_decode_test.cpp)
target_include_directories(aetherd_amp_decode_test PRIVATE src)
target_link_libraries(aetherd_amp_decode_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(aetherd_amp_decode_test PROPERTIES AUTOMOC ON)
add_test(NAME aetherd_amp_decode_test COMMAND aetherd_amp_decode_test)

add_executable(tuner_model_test
    tests/tuner_model_test.cpp
    src/models/TunerModel.cpp
    src/core/TgxlConnection.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(tuner_model_test PRIVATE src)
target_link_libraries(tuner_model_test PRIVATE Qt6::Core Qt6::Network Qt6::Test)
set_target_properties(tuner_model_test PROPERTIES AUTOMOC ON)
add_test(NAME tuner_model_test COMMAND tuner_model_test)

add_executable(aetherd_tuner_decode_test tests/aetherd_tuner_decode_test.cpp)
target_include_directories(aetherd_tuner_decode_test PRIVATE src)
target_link_libraries(aetherd_tuner_decode_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(aetherd_tuner_decode_test PROPERTIES AUTOMOC ON)
add_test(NAME aetherd_tuner_decode_test COMMAND aetherd_tuner_decode_test)

add_executable(aetherd_amp_tuner_encode_test tests/aetherd_amp_tuner_encode_test.cpp)
target_include_directories(aetherd_amp_tuner_encode_test PRIVATE src)
target_link_libraries(aetherd_amp_tuner_encode_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(aetherd_amp_tuner_encode_test PROPERTIES AUTOMOC ON)
add_test(NAME aetherd_amp_tuner_encode_test COMMAND aetherd_amp_tuner_encode_test)

# No sockets are opened: parser input, injected backends, and transport callbacks only.
add_executable(flex_setup_observation_test tests/flex_setup_observation_test.cpp)
target_include_directories(flex_setup_observation_test PRIVATE src tests)
target_link_libraries(flex_setup_observation_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(flex_setup_observation_test PROPERTIES AUTOMOC ON)
add_test(NAME flex_setup_observation_test COMMAND flex_setup_observation_test)

add_executable(usb_cable_model_test
    tests/usb_cable_model_test.cpp
    src/core/backends/flex/FlexSetupStatus.cpp
    src/models/UsbCableModel.cpp
)
target_include_directories(usb_cable_model_test PRIVATE src)
target_link_libraries(usb_cable_model_test PRIVATE Qt6::Core Qt6::Test)
set_target_properties(usb_cable_model_test PROPERTIES AUTOMOC ON)
add_test(NAME usb_cable_model_test COMMAND usb_cable_model_test)

add_executable(async_log_writer_test
    tests/async_log_writer_test.cpp
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(async_log_writer_test PRIVATE src)
target_link_libraries(async_log_writer_test PRIVATE Qt6::Core)
if(UNIX)
    target_link_libraries(async_log_writer_test PRIVATE pthread)
endif()
set_target_properties(async_log_writer_test PROPERTIES AUTOMOC ON)
add_test(NAME async_log_writer_test COMMAND async_log_writer_test)

# Support & Diagnostics category toggle must enable Info alongside Debug
# (#4419): most categories declare a QtWarningMsg threshold, and the filter
# rules previously re-enabled .debug only, leaving every qCInfo on those
# categories unreachable.
add_executable(log_manager_filter_rules_test
    tests/log_manager_filter_rules_test.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(log_manager_filter_rules_test PRIVATE src)
target_link_libraries(log_manager_filter_rules_test PRIVATE Qt6::Core)
if(UNIX)
    target_link_libraries(log_manager_filter_rules_test PRIVATE pthread)
endif()
set_target_properties(log_manager_filter_rules_test PROPERTIES AUTOMOC ON)
add_test(NAME log_manager_filter_rules_test COMMAND log_manager_filter_rules_test)

add_executable(log_manager_file_test
    tests/log_manager_file_test.cpp
)
target_include_directories(log_manager_file_test PRIVATE src tests)
target_link_libraries(log_manager_file_test PRIVATE aethercore Qt6::Core)
if(UNIX)
    target_link_libraries(log_manager_file_test PRIVATE pthread)
endif()
set_target_properties(log_manager_file_test PROPERTIES AUTOMOC ON)
add_test(NAME log_manager_file_test COMMAND log_manager_file_test)

# Audio summaries reach the log one record per detail line, so the writer's
# CR/LF fold never runs them together.
add_executable(audio_summary_logger_test
    tests/audio_summary_logger_test.cpp
)
target_include_directories(audio_summary_logger_test PRIVATE src)
target_link_libraries(audio_summary_logger_test PRIVATE aethercore Qt6::Core)
add_test(NAME audio_summary_logger_test COMMAND audio_summary_logger_test)

# Windows Firewall verdicts and Fix command, and failed external-request
# logging (aether.network). Pure logic; the COM inspection compiles on Windows
# only, so this runs everywhere.
add_executable(windows_firewall_network_diagnostics_test
    tests/windows_firewall_network_diagnostics_test.cpp
    src/core/WindowsFirewall.cpp
    $<TARGET_OBJECTS:aether_test_network_diagnostics>
)
target_include_directories(windows_firewall_network_diagnostics_test PRIVATE src)
target_link_libraries(windows_firewall_network_diagnostics_test PRIVATE Qt6::Core Qt6::Network)
if(WIN32)
    target_link_libraries(windows_firewall_network_diagnostics_test PRIVATE ole32 oleaut32 shell32)
endif()
add_test(NAME windows_firewall_network_diagnostics_test
         COMMAND windows_firewall_network_diagnostics_test)

# Pre-filled GitHub issue body + redaction-at-render guarantee (#3705).
# IssueReport.cpp depends only on redactPii (AsyncLogWriter.cpp) — no
# RadioModel — so the redaction contract is unit-testable in isolation.
add_executable(issue_report_test
    tests/issue_report_test.cpp
    src/core/IssueReport.cpp
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(issue_report_test PRIVATE src src/core)
target_link_libraries(issue_report_test PRIVATE Qt6::Core)
if(UNIX)
    target_link_libraries(issue_report_test PRIVATE pthread)
endif()
set_target_properties(issue_report_test PROPERTIES AUTOMOC ON)
add_test(NAME issue_report_test COMMAND issue_report_test)

add_executable(perf_telemetry_test
    tests/perf_telemetry_test.cpp
    src/core/PerfTelemetry.cpp
    # LogManager.cpp owns the lcPerf Q_LOGGING_CATEGORY definition (per
    # the Q_LOGGING_CATEGORY consolidation in #2770); LogManager has AsyncLogWriter
    # as a member which transitively needs AppSettings, so all three .cpp
    # files come along to satisfy the ctor/dtor chain at link time.
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(perf_telemetry_test PRIVATE src)
target_link_libraries(perf_telemetry_test PRIVATE Qt6::Core)
if(UNIX)
    target_link_libraries(perf_telemetry_test PRIVATE pthread)
endif()
set_target_properties(perf_telemetry_test PROPERTIES AUTOMOC ON)
add_test(NAME perf_telemetry_test COMMAND perf_telemetry_test)

add_executable(memory_telemetry_test
    tests/memory_telemetry_test.cpp
    src/core/MemoryTelemetry.cpp
)
target_include_directories(memory_telemetry_test PRIVATE src)
target_link_libraries(memory_telemetry_test PRIVATE Qt6::Core)
add_test(NAME memory_telemetry_test COMMAND memory_telemetry_test)

add_executable(memory_recall_policy_test
    tests/memory_recall_policy_test.cpp
    src/core/MemoryFieldValues.cpp
)
target_include_directories(memory_recall_policy_test PRIVATE src)
target_link_libraries(memory_recall_policy_test PRIVATE Qt6::Core)
add_test(NAME memory_recall_policy_test COMMAND memory_recall_policy_test)

add_executable(net_recurrence_test
    tests/net_recurrence_test.cpp
    src/core/NetRecurrence.cpp
)
target_include_directories(net_recurrence_test PRIVATE src)
target_link_libraries(net_recurrence_test PRIVATE Qt6::Core)
add_test(NAME net_recurrence_test COMMAND net_recurrence_test)

add_executable(net_schedule_store_test
    tests/net_schedule_store_test.cpp
    src/core/NetScheduleService.cpp
    src/core/NetSchedulePlanner.cpp
    src/core/NetRecurrence.cpp
    src/core/NetScheduleStore.cpp
)
target_include_directories(net_schedule_store_test PRIVATE src)
target_link_libraries(net_schedule_store_test PRIVATE Qt6::Core)
add_test(NAME net_schedule_store_test COMMAND net_schedule_store_test)

add_executable(net_schedule_planner_test
    tests/net_schedule_planner_test.cpp
    src/core/NetSchedulePlanner.cpp
    src/core/NetRecurrence.cpp
)
target_include_directories(net_schedule_planner_test PRIVATE src)
target_link_libraries(net_schedule_planner_test PRIVATE Qt6::Core)
add_test(NAME net_schedule_planner_test COMMAND net_schedule_planner_test)

add_executable(memory_field_values_test
    tests/memory_field_values_test.cpp
    src/core/MemoryFieldValues.cpp
)
target_include_directories(memory_field_values_test PRIVATE src)
target_link_libraries(memory_field_values_test PRIVATE Qt6::Core)
add_test(NAME memory_field_values_test COMMAND memory_field_values_test)

add_executable(ctcss_tone_label_test
    tests/ctcss_tone_label_test.cpp
)
target_include_directories(ctcss_tone_label_test PRIVATE src)
target_link_libraries(ctcss_tone_label_test PRIVATE Qt6::Widgets)
add_test(NAME ctcss_tone_label_test COMMAND ctcss_tone_label_test)
set_tests_properties(ctcss_tone_label_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(local_memory_store_test
    tests/local_memory_store_test.cpp
    src/core/LocalMemoryStore.cpp
)
target_include_directories(local_memory_store_test PRIVATE src)
target_link_libraries(local_memory_store_test PRIVATE Qt6::Core)
add_test(NAME local_memory_store_test COMMAND local_memory_store_test)

add_executable(local_memory_bank_test
    tests/local_memory_bank_test.cpp
    src/core/LocalMemoryBank.cpp
    src/core/LocalMemoryStore.cpp
    src/core/MemoryFieldValues.cpp
    src/core/backends/MemoryWireCodec.cpp
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(local_memory_bank_test PRIVATE src)
target_link_libraries(local_memory_bank_test PRIVATE Qt6::Core)
add_test(NAME local_memory_bank_test COMMAND local_memory_bank_test)

# Socket-free injection of backend memory deltas; no radio connection or peer.
add_executable(stored_control_routing_test tests/stored_control_routing_test.cpp)
target_include_directories(stored_control_routing_test PRIVATE src tests)
target_link_libraries(stored_control_routing_test PRIVATE aethercore Qt6::Core)
add_test(NAME stored_control_routing_test COMMAND stored_control_routing_test)
set_tests_properties(stored_control_routing_test PROPERTIES TIMEOUT 45)

add_executable(stored_control_dialogs_test
    tests/stored_control_dialogs_test.cpp
    src/gui/ProfileManagerDialog.cpp
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    src/gui/MemoryDialog.cpp
    src/gui/MemoryCommands.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(stored_control_dialogs_test PRIVATE src tests)
target_link_libraries(stored_control_dialogs_test PRIVATE aethercore Qt6::Core Qt6::Widgets Qt6::Test)
set_target_properties(stored_control_dialogs_test PROPERTIES AUTOMOC ON)
add_test(NAME stored_control_dialogs_test COMMAND stored_control_dialogs_test)
set_tests_properties(stored_control_dialogs_test PROPERTIES TIMEOUT 60 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(memory_import_test tests/memory_import_test.cpp)
target_include_directories(memory_import_test PRIVATE src tests)
target_link_libraries(memory_import_test PRIVATE aethercore Qt6::Core)
add_test(NAME memory_import_test COMMAND memory_import_test)

# Pure policy assertions extracted from the retired broad capability target.
add_executable(memory_filter_policy_test tests/memory_filter_policy_test.cpp)
target_include_directories(memory_filter_policy_test PRIVATE src)
target_link_libraries(memory_filter_policy_test PRIVATE Qt6::Core)
add_test(NAME memory_filter_policy_test COMMAND memory_filter_policy_test)

add_executable(memory_csv_compat_test
    tests/memory_csv_compat_test.cpp
    src/core/MemoryCsvCompat.cpp
    src/core/MemoryFieldValues.cpp
)
target_include_directories(memory_csv_compat_test PRIVATE src)
target_compile_definitions(memory_csv_compat_test PRIVATE
    CHIRP_SAMPLE_CSV="${CMAKE_CURRENT_SOURCE_DIR}/docs/automation/sample-chirp-memories.csv")
target_link_libraries(memory_csv_compat_test PRIVATE Qt6::Core)
add_test(NAME memory_csv_compat_test COMMAND memory_csv_compat_test)

# Socket-free engine ownership/cancellation policy; no radio or peer process.
add_executable(tx_coordinator_test
    tests/tx_coordinator_test.cpp
    $<TARGET_OBJECTS:aether_test_tx_coordinator>
)
target_include_directories(tx_coordinator_test PRIVATE src)
target_link_libraries(tx_coordinator_test PRIVATE Qt6::Core)
add_test(NAME tx_coordinator_test COMMAND tx_coordinator_test)

# Socket-free: independent grants, injected monotonic clock and stop evidence.
# No firmware peer; injected confirmations do not qualify a production backend.
add_executable(tx_grant_manager_test
    tests/tx_grant_manager_test.cpp
    $<TARGET_OBJECTS:aether_test_tx_coordinator>
    src/core/TxGrantManager.cpp
)
target_include_directories(tx_grant_manager_test PRIVATE src)
target_link_libraries(tx_grant_manager_test PRIVATE Qt6::Core)
add_test(NAME tx_grant_manager_test COMMAND tx_grant_manager_test)

# Socket-free: production models with injected backend command recorders.
# Socket-free production TUNE output ownership regression.
add_executable(tune_inhibit_restore_test tests/tune_inhibit_restore_test.cpp)
target_include_directories(tune_inhibit_restore_test PRIVATE src tests)
target_link_libraries(tune_inhibit_restore_test PRIVATE aethercore Qt6::Core)
add_test(NAME tune_inhibit_restore_test COMMAND tune_inhibit_restore_test)

# Typed transmit services, injected final writers, and lifecycle races; no sockets or RF.
add_executable(transmit_services_test tests/transmit_services_test.cpp)
target_include_directories(transmit_services_test PRIVATE src tests)
target_link_libraries(transmit_services_test PRIVATE aethercore Qt6::Core)
add_test(NAME transmit_services_test COMMAND transmit_services_test)

# RTTY transmit (#7814): the coordinator's RTTY activity through the real
# RadioModel with an injected recording backend. Socket-free, no radio.
add_executable(rtty_transmit_test tests/rtty_transmit_test.cpp)
target_include_directories(rtty_transmit_test PRIVATE src tests)
target_link_libraries(rtty_transmit_test PRIVATE aethercore Qt6::Core)
add_test(NAME rtty_transmit_test COMMAND rtty_transmit_test)

# The RTTY pane's transmit text and settings (#7814), read as the transmitter
# reads them: order, echo, Stop, the idle limit, REV. No radio or audio device.
add_executable(rtty_tx_stream_test tests/rtty_tx_stream_test.cpp)
target_include_directories(rtty_tx_stream_test PRIVATE src tests)
target_link_libraries(rtty_tx_stream_test PRIVATE aethercore Qt6::Core)
add_test(NAME rtty_tx_stream_test COMMAND rtty_tx_stream_test)

# A key objection (RFC #6237) at every key-on gate, never on an un-key, CW once
# per message, VOX on, DVK, NAVTEX and the tuner's own autotune. An injected
# backend records what is dispatched; no socket, no radio, no device.
add_executable(key_objection_gate_test tests/key_objection_gate_test.cpp)
target_include_directories(key_objection_gate_test PRIVATE src tests)
target_link_libraries(key_objection_gate_test PRIVATE aethercore Qt6::Core)
add_test(NAME key_objection_gate_test COMMAND key_objection_gate_test)
# Socket-free production NetCW encoder, scheduler, session and local PTT lifecycle.
add_executable(flex_cw_controls_test tests/flex_cw_controls_test.cpp)
target_include_directories(flex_cw_controls_test PRIVATE src tests)
target_link_libraries(flex_cw_controls_test PRIVATE aethercore Qt6::Core)
add_test(NAME flex_cw_controls_test COMMAND flex_cw_controls_test)

# Host transmit time-out (RFC #7021): the timer, warning and release latch on
# an injected clock. Pure policy, no Qt event loop, no socket.
add_executable(tx_timeout_guard_test
    tests/tx_timeout_guard_test.cpp
    src/models/TxTimeoutGuard.cpp)
target_include_directories(tx_timeout_guard_test PRIVATE src)
target_link_libraries(tx_timeout_guard_test PRIVATE Qt6::Core)
add_test(NAME tx_timeout_guard_test COMMAND tx_timeout_guard_test)

# The same time-out on RadioModel's arming, stop and admission paths. Socket-
# free: a bare RadioModel, the keyed edge emitted by hand, the clock injected.
add_executable(tx_timeout_radio_model_test tests/tx_timeout_radio_model_test.cpp)
target_include_directories(tx_timeout_radio_model_test PRIVATE src tests)
target_link_libraries(tx_timeout_radio_model_test PRIVATE aethercore Qt6::Core)
add_test(NAME tx_timeout_radio_model_test COMMAND tx_timeout_radio_model_test)

# Injected TX status, timeout ownership and WSPR stream selection.
add_executable(tx_routing_policy_test tests/tx_routing_policy_test.cpp)
target_include_directories(tx_routing_policy_test PRIVATE src tests)
target_link_libraries(tx_routing_policy_test PRIVATE aethercore Qt6::Core)
add_test(NAME tx_routing_policy_test COMMAND tx_routing_policy_test)

add_executable(tci_cw_msg_test tests/tci_cw_msg_test.cpp)
target_include_directories(tci_cw_msg_test PRIVATE src tests)
target_link_libraries(tci_cw_msg_test PRIVATE aethercore Qt6::Core)
add_test(NAME tci_cw_msg_test COMMAND tci_cw_msg_test)

add_executable(tx_operation_integration_test tests/tx_operation_integration_test.cpp)
target_include_directories(tx_operation_integration_test PRIVATE src tests)
target_link_libraries(tx_operation_integration_test PRIVATE aethercore Qt6::Core)
add_test(NAME tx_operation_integration_test COMMAND tx_operation_integration_test)

# Ownership/cancellation for the real VoiceKeyerTxRoute (RFC #4214), which
# FakeTxAudioRoute stands in for in generated_audio_transmitter_test. Links
# aethercore and drives the route directly; no socket is opened.
add_executable(voice_keyer_tx_route_test tests/voice_keyer_tx_route_test.cpp)
target_include_directories(voice_keyer_tx_route_test PRIVATE src tests)
target_link_libraries(voice_keyer_tx_route_test PRIVATE aethercore Qt6::Core)
add_test(NAME voice_keyer_tx_route_test COMMAND voice_keyer_tx_route_test)

# RadioModel's `transmit dax` holder table (#6538, #6579): overlapping holders
# release in any order, the restore waits for RX, an outside change wins.
# Socket-free: a bare RadioModel. Links aethercore.
add_executable(transmit_dax_hold_test tests/transmit_dax_hold_test.cpp)
target_include_directories(transmit_dax_hold_test PRIVATE src tests)
target_link_libraries(transmit_dax_hold_test PRIVATE aethercore Qt6::Core)
add_test(NAME transmit_dax_hold_test COMMAND transmit_dax_hold_test)

# Why REC refuses: VOX would key the radio (measured on a FLEX-6600), or the
# radio's mic source is not the PC. Header-only policy, no radio.
add_executable(voice_keyer_record_gate_test tests/voice_keyer_record_gate_test.cpp)
target_include_directories(voice_keyer_record_gate_test PRIVATE src)
target_link_libraries(voice_keyer_record_gate_test PRIVATE Qt6::Core)
add_test(NAME voice_keyer_record_gate_test COMMAND voice_keyer_record_gate_test)

# Which keyer the panel is bound to, and RFC #4214's condition that a source
# change never retargets a running operation. Socket-free: a bare RadioModel,
# no AudioEngine. QSignalSpy needs Qt6::Test.
add_executable(voice_keyer_controller_test tests/voice_keyer_controller_test.cpp)
target_include_directories(voice_keyer_controller_test PRIVATE src tests)
target_link_libraries(voice_keyer_controller_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME voice_keyer_controller_test COMMAND voice_keyer_controller_test)

# The voice keyer's VOX hold and its disconnect unkey, driven through the real
# controller, TransmitModel and RadioModel with a recording backend (#6292
# review). Socket-free; AudioEngine is constructed but never started.
add_executable(voice_keyer_radio_test tests/voice_keyer_radio_test.cpp)
target_include_directories(voice_keyer_radio_test PRIVATE src tests)
target_link_libraries(voice_keyer_radio_test PRIVATE aethercore Qt6::Core)
add_test(NAME voice_keyer_radio_test COMMAND voice_keyer_radio_test)

# AetherTX's SEND through the real keyer route and RadioModel: its stops and the
# operator's PTT taking over. Socket-free; AudioEngine is never started.
add_executable(recording_sender_test tests/recording_sender_test.cpp)
target_include_directories(recording_sender_test PRIVATE src tests)
target_link_libraries(recording_sender_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME recording_sender_test COMMAND recording_sender_test)

# Inject PCM through the backend and capture queued writes in memory.
add_executable(flex_tx_audio_test tests/flex_tx_audio_test.cpp)
target_include_directories(flex_tx_audio_test PRIVATE src tests)
target_link_libraries(flex_tx_audio_test PRIVATE aethercore Qt6::Core)
add_test(NAME flex_tx_audio_test COMMAND flex_tx_audio_test)

add_executable(tx_audio_context_test tests/tx_audio_context_test.cpp)
target_include_directories(tx_audio_context_test PRIVATE src)
target_link_libraries(tx_audio_context_test PRIVATE aethercore Qt6::Core)
add_test(NAME tx_audio_context_test COMMAND tx_audio_context_test)

add_executable(transmit_model_apd_test
    tests/transmit_model_apd_test.cpp
)
target_include_directories(transmit_model_apd_test PRIVATE src)
target_link_libraries(transmit_model_apd_test PRIVATE aethercore Qt6::Core Qt6::Test)
if(UNIX)
    target_link_libraries(transmit_model_apd_test PRIVATE pthread)
endif()
set_target_properties(transmit_model_apd_test PROPERTIES AUTOMOC ON)
add_test(NAME transmit_model_apd_test COMMAND transmit_model_apd_test)

# Runtime Monitor dialog (#2554): construct/show/hide, synthetic samples driven into
# the thread table, the threshold alert, the Logs filters and the tail across a reset.
# Needs QApplication + Widgets; offscreen.
add_executable(system_info_dialog_test
    tests/system_info_dialog_test.cpp
    src/gui/SystemInfoDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    src/core/SystemInfo.cpp
    src/core/SystemInfoCollector.cpp
    src/core/MemoryTelemetry.cpp
    src/core/ThreadName.cpp
    src/core/ExternalFilePath.cpp
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(system_info_dialog_test PRIVATE src tests)
target_link_libraries(system_info_dialog_test PRIVATE Qt6::Widgets Qt6::Test)
if(WIN32)
    target_link_libraries(system_info_dialog_test PRIVATE shell32 ole32 uuid)
endif()
set_target_properties(system_info_dialog_test PROPERTIES AUTOMOC ON)
add_test(NAME system_info_dialog_test COMMAND system_info_dialog_test)
set_tests_properties(system_info_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Help guide search tests - needs QApplication + Widgets.
add_executable(help_dialog_test
    tests/help_dialog_test.cpp
    src/gui/HelpDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    # HelpDialog.cpp calls ThemeManager::resolve() post-Phase-2 migration;
    # pull in the manager + its logging deps so the test links.
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(help_dialog_test PRIVATE src tests)
# AETHER_SOURCE_DIR: the link test opens the real resources/help page.
target_compile_definitions(help_dialog_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(help_dialog_test PRIVATE
    Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(help_dialog_test PROPERTIES AUTOMOC ON)
add_test(NAME help_dialog_test COMMAND help_dialog_test)
set_tests_properties(help_dialog_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# SwrSweepLicenseDialog::confirm() — remembered-answer short-circuit and when
# the answer is stored.  No MainWindow required; confirm() only needs
# AppSettings and QDialog::exec(); the test dismisses the modal from a timer.
add_executable(swr_sweep_license_dialog_test
    tests/swr_sweep_license_dialog_test.cpp
    src/gui/SwrSweepLicenseDialog.cpp
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(swr_sweep_license_dialog_test PRIVATE src)
target_link_libraries(swr_sweep_license_dialog_test PRIVATE
    Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(swr_sweep_license_dialog_test PROPERTIES AUTOMOC ON)
add_test(NAME swr_sweep_license_dialog_test COMMAND swr_sweep_license_dialog_test)
set_tests_properties(swr_sweep_license_dialog_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# In-app links to docs.aethersdr.com (src/gui/DocsLinks.h, header-only): the
# Help menu's documentation block, the docs pages the app links to, and the
# "Full documentation:" line in each bundled resources/help page. Reads
# docs/user/ and resources/help/ as text; a URL handler stands in for the
# browser, so nothing opens.
add_executable(docs_links_test tests/docs_links_test.cpp)
target_include_directories(docs_links_test PRIVATE src)
target_compile_definitions(docs_links_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(docs_links_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
set_target_properties(docs_links_test PROPERTIES AUTOMOC ON)
add_test(NAME docs_links_test COMMAND docs_links_test)
set_tests_properties(docs_links_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

# FreeDV Reporter status-message row (#4231) and its canon window: the
# resizer, legacy geometry, an opaque field menu. Guarded like the dialog
# itself — FreeDvReporterDialog only exists when WebSockets are available.
# Dialog-side only: the test never reaches qso.freedv.org.
if(Qt6WebSockets_FOUND)
    # src/gui/ sources belong to the AetherSDR executable rather than
    # aethercore, so the dialog's GUI dependencies are listed explicitly;
    # SliceModel/ThemeManager/settings come in via aethercore.
    add_executable(freedv_reporter_message_test
        tests/freedv_reporter_message_test.cpp
        src/gui/FreeDvReporterDialog.cpp
        src/gui/FreeDvReporterModel.cpp
        $<TARGET_OBJECTS:aether_test_canon_window>
        $<TARGET_OBJECTS:aether_test_frameless_resizer>
        $<TARGET_OBJECTS:aether_test_resources>
    )
    target_include_directories(freedv_reporter_message_test PRIVATE src)
    target_link_libraries(freedv_reporter_message_test PRIVATE
        aethercore Qt6::Core Qt6::Widgets Qt6::Test
    )
    set_target_properties(freedv_reporter_message_test PROPERTIES AUTOMOC ON)
    add_test(NAME freedv_reporter_message_test
             COMMAND freedv_reporter_message_test)
    set_tests_properties(freedv_reporter_message_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    # Which of the reporter server's bundled events make a spot. No network.
    add_executable(freedv_bulk_update_test tests/freedv_bulk_update_test.cpp)
    target_include_directories(freedv_bulk_update_test PRIVATE src)
    target_link_libraries(freedv_bulk_update_test PRIVATE
        aethercore Qt6::Core Qt6::Test
    )
    add_test(NAME freedv_bulk_update_test COMMAND freedv_bulk_update_test)
endif()

# Regression guard for #3662: the AetherControl window must never demand a
# minimum height taller than the screen (auto-engages compact when it would).
add_executable(flex_control_dialog_size_test
    tests/flex_control_dialog_size_test.cpp
    src/gui/FlexControlDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_slice_label>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_slice_model>
    $<TARGET_OBJECTS:aether_test_digital_voice_mode_registry>
    src/core/KiwiSdrProtocol.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(flex_control_dialog_size_test PRIVATE src)
target_link_libraries(flex_control_dialog_size_test PRIVATE
    Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(flex_control_dialog_size_test PROPERTIES AUTOMOC ON)
add_test(NAME flex_control_dialog_size_test COMMAND flex_control_dialog_size_test)
set_tests_properties(flex_control_dialog_size_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# AetherControl is a canon workspace (#6239): geometry under its old key,
# Escape releases a captured knob before it closes the window, and the
# captured ring is the success token in both themes.
add_executable(aethercontrol_window_test
    tests/aethercontrol_window_test.cpp
    src/gui/FlexControlDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_slice_label>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_slice_model>
    $<TARGET_OBJECTS:aether_test_digital_voice_mode_registry>
    src/core/KiwiSdrProtocol.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(aethercontrol_window_test PRIVATE src)
target_link_libraries(aethercontrol_window_test PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test
)
set_target_properties(aethercontrol_window_test PROPERTIES AUTOMOC ON)
add_test(NAME aethercontrol_window_test COMMAND aethercontrol_window_test)
set_tests_properties(aethercontrol_window_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The multiFLEX Dashboard is a canon dialog: chrome, geometry carried over
# from PersistentDialog, and the Enabled / Disabled colors in both themes.
add_executable(multiflex_dashboard_window_test
    tests/multiflex_dashboard_window_test.cpp
    src/gui/MultiFlexDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(multiflex_dashboard_window_test PRIVATE src tests)
target_link_libraries(multiflex_dashboard_window_test PRIVATE
    aethercore Qt6::Gui Qt6::Widgets Qt6::Test
)
set_target_properties(multiflex_dashboard_window_test PROPERTIES AUTOMOC ON)
add_test(NAME multiflex_dashboard_window_test COMMAND multiflex_dashboard_window_test)
set_tests_properties(multiflex_dashboard_window_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# NR2's FFTW Wisdom window is a canon tool window: chrome, sheet, cancel,
# planner reports and outcomes. No planner runs; no socket.
add_executable(nr2_wisdom_window_test
    tests/nr2_wisdom_window_test.cpp
    src/gui/Nr2WisdomDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(nr2_wisdom_window_test PRIVATE src tests)
target_link_libraries(nr2_wisdom_window_test PRIVATE
    aethercore Qt6::Gui Qt6::Widgets Qt6::Test
)
set_target_properties(nr2_wisdom_window_test PROPERTIES AUTOMOC ON)
add_test(NAME nr2_wisdom_window_test COMMAND nr2_wisdom_window_test)
set_tests_properties(nr2_wisdom_window_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(connection_workspace_test
    tests/connection_workspace_test.cpp
    $<TARGET_OBJECTS:aether_test_connection_panel>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(connection_workspace_test PRIVATE src tests)
target_link_libraries(connection_workspace_test PRIVATE aethercore Qt6::Widgets Qt6::Test)
set_target_properties(connection_workspace_test PROPERTIES AUTOMOC ON)
add_test(NAME connection_workspace_test COMMAND connection_workspace_test)
set_tests_properties(connection_workspace_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(connection_panel_size_test
    tests/connection_panel_size_test.cpp
    $<TARGET_OBJECTS:aether_test_connection_panel>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
)
target_include_directories(connection_panel_size_test PRIVATE src tests)
target_link_libraries(connection_panel_size_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Widgets Qt6::Test
)
target_compile_definitions(connection_panel_size_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(connection_panel_size_test PROPERTIES AUTOMOC ON)
add_test(NAME connection_panel_size_test COMMAND connection_panel_size_test)
set_tests_properties(connection_panel_size_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The VPN source-path picker keeps the operator's own pick across family
# flips while the address is edited. Socket-free, with fixed interface snapshots.
add_executable(connection_panel_source_pick_test
    tests/connection_panel_source_pick_test.cpp
    $<TARGET_OBJECTS:aether_test_connection_panel>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
)
target_include_directories(connection_panel_source_pick_test PRIVATE src tests)
target_link_libraries(connection_panel_source_pick_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Widgets
)
set_target_properties(connection_panel_source_pick_test PROPERTIES AUTOMOC ON)
add_test(NAME connection_panel_source_pick_test COMMAND connection_panel_source_pick_test)
set_tests_properties(connection_panel_source_pick_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The Hermes-Lite 2 UDP port for a relay or port forward: its row, the saved
# port and the default for older saved addresses. Socket-free.
add_executable(connection_panel_hl2_port_test
    tests/connection_panel_hl2_port_test.cpp
    $<TARGET_OBJECTS:aether_test_connection_panel>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
)
target_include_directories(connection_panel_hl2_port_test PRIVATE src tests)
target_link_libraries(connection_panel_hl2_port_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Widgets
)
set_target_properties(connection_panel_hl2_port_test PROPERTIES AUTOMOC ON)
add_test(NAME connection_panel_hl2_port_test COMMAND connection_panel_hl2_port_test)
set_tests_properties(connection_panel_hl2_port_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The rtl_tcp server choice: its port row, endpoint identity and saved port.
# Stops at the connect request; socket-free.
if(AETHER_BACKEND_RTL)
    add_executable(connection_panel_rtl_server_test
        tests/connection_panel_rtl_server_test.cpp
        $<TARGET_OBJECTS:aether_test_connection_panel>
        $<TARGET_OBJECTS:aether_test_canon_window>
        $<TARGET_OBJECTS:aether_test_persistent_dialog>
        $<TARGET_OBJECTS:aether_test_frameless_resizer>
        $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    )
    target_include_directories(connection_panel_rtl_server_test PRIVATE src tests)
    target_link_libraries(connection_panel_rtl_server_test PRIVATE
        aethercore Qt6::Core Qt6::Network Qt6::Widgets
    )
    set_target_properties(connection_panel_rtl_server_test PROPERTIES AUTOMOC ON)
    add_test(NAME connection_panel_rtl_server_test COMMAND connection_panel_rtl_server_test)
    set_tests_properties(connection_panel_rtl_server_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

# Leaving minimal mode after a launch in it must not draw the spectrum's first
# QRhi frame inside the exit's resize cascade (#5915; #4363, #4990). Plain
# widgets, offscreen, no GPU; the MainWindow ordering is read from the source,
# since MainWindow is not linked into test targets.
add_executable(minimal_mode_exit_order_test
    tests/minimal_mode_exit_order_test.cpp
)
target_link_libraries(minimal_mode_exit_order_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
target_compile_definitions(minimal_mode_exit_order_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME minimal_mode_exit_order_test COMMAND minimal_mode_exit_order_test)
set_tests_properties(minimal_mode_exit_order_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# A startup auto-connect that gives up must reopen the connection dialog rather
# than leave the "Looking for your radio…" overlay up with no way back.
#
# Socket-free: inject the directed-probe outcome; never start radio discovery,
# open a transport, or consult the operator's keychain.
add_executable(startup_autoconnect_lockout_test
    tests/startup_autoconnect_lockout_test.cpp
    $<TARGET_OBJECTS:aether_test_connection_panel>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
)
target_include_directories(startup_autoconnect_lockout_test PRIVATE src tests)
target_link_libraries(startup_autoconnect_lockout_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Widgets Qt6::Test
)
set_target_properties(startup_autoconnect_lockout_test PROPERTIES AUTOMOC ON)
add_test(NAME startup_autoconnect_lockout_test COMMAND startup_autoconnect_lockout_test)
set_tests_properties(startup_autoconnect_lockout_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# FramelessResizer's clampManualResize()/windowOwnsChain() pure-logic
# helpers (#4827/#4829 review). offscreen never exercises the real manual
# resize path end-to-end (see FramelessResizer.h), so this is coverage for
# the arithmetic and parent-chain matching in isolation, not a replacement
# for the PR's own real-X11-input proof.
#
# Built and executed unfiltered post-merge on main
# (.github/workflows/full-suite.yml) and again weekly under the sanitizers,
# like every other Linux test; CI's Linux PR job builds no tests, and the
# per-PR gate in ci.yml is frozen and does not take new entries
# (docs/agents/tests-ci.md, "Gate integrity"). Pure arithmetic and four bare
# QWindows, no widgets/sockets/wall clock, milliseconds to run.
add_executable(frameless_resizer_test
    tests/frameless_resizer_test.cpp
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
)
target_include_directories(frameless_resizer_test PRIVATE src tests)
target_link_libraries(frameless_resizer_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Widgets Qt6::Test
)
set_target_properties(frameless_resizer_test PROPERTIES AUTOMOC ON)
add_test(NAME frameless_resizer_test COMMAND frameless_resizer_test)
set_tests_properties(frameless_resizer_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The two prompts that show a GitHub release tag (#6405): the tag is escaped
# in the rich-text "Outdated Version" body and the "Update Available" box is
# plain text. The tag is passed in; no network, no sockets.
add_executable(release_tag_text_test tests/release_tag_text_test.cpp)
target_include_directories(release_tag_text_test PRIVATE src)
target_link_libraries(release_tag_text_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
add_test(NAME release_tag_text_test COMMAND release_tag_text_test)
set_tests_properties(release_tag_text_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# FlexControl port-loss recovery (#4574). Guarded on SERIALPORT for the same
# reason FlexControlManager itself is: the whole class is inside
# #ifdef HAVE_SERIALPORT, so without Qt SerialPort there is nothing to test.
if(TARGET Qt6::SerialPort)
    add_executable(flex_control_recovery_test
        tests/flex_control_recovery_test.cpp
    )
    target_include_directories(flex_control_recovery_test PRIVATE src)
    # aethercore already carries FlexControlManager and the logging category it
    # uses; compiling the .cpp standalone would drag in LogManager -> AppSettings
    # -> AsyncLogWriter and need most of the core library linked by hand anyway.
    target_link_libraries(flex_control_recovery_test PRIVATE
        aethercore Qt6::Core Qt6::SerialPort Qt6::Test
    )
    set_target_properties(flex_control_recovery_test PROPERTIES AUTOMOC ON)
    add_test(NAME flex_control_recovery_test COMMAND flex_control_recovery_test)
endif()

# A serial CW key or paddle line already active at port open keys nothing until
# released and pressed (the PTT pins' rule). Injected samples; no port opened.
if(TARGET Qt6::SerialPort)
    add_executable(serial_cw_key_baseline_test tests/serial_cw_key_baseline_test.cpp)
    target_include_directories(serial_cw_key_baseline_test PRIVATE src tests)
    target_link_libraries(serial_cw_key_baseline_test PRIVATE aethercore Qt6::Core Qt6::SerialPort)
    add_test(NAME serial_cw_key_baseline_test COMMAND serial_cw_key_baseline_test)
endif()

if(NOT WIN32)
    set(_serial_win32_close_dir "${CMAKE_CURRENT_BINARY_DIR}/serial_win32_close")
    set(_serial_win32_close_moc
        "${_serial_win32_close_dir}/serial_port_controller_win32_moc.inc")
    file(MAKE_DIRECTORY "${_serial_win32_close_dir}")
    add_custom_command(
        OUTPUT "${_serial_win32_close_moc}"
        COMMAND Qt6::moc -DQ_OS_WIN
            "${CMAKE_CURRENT_SOURCE_DIR}/src/core/SerialPortController.h"
            -o "${_serial_win32_close_moc}"
        DEPENDS src/core/SerialPortController.h
        VERBATIM
    )
    add_executable(serial_win32_close_test
        tests/serial_win32_close_test.cpp
        "${_serial_win32_close_moc}"
    )
    set_target_properties(serial_win32_close_test PROPERTIES AUTOMOC OFF)
    target_include_directories(serial_win32_close_test PRIVATE
        src src/core tests tests/win32_serial "${_serial_win32_close_dir}")
    target_link_libraries(serial_win32_close_test PRIVATE aethercore Qt6::Core)
    add_test(NAME serial_win32_close_test COMMAND serial_win32_close_test)
    set_tests_properties(serial_win32_close_test PROPERTIES TIMEOUT 60)
endif()

add_executable(pan_layout_dialog_size_test
    tests/pan_layout_dialog_size_test.cpp
    src/gui/PanLayoutDialog.cpp
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(pan_layout_dialog_size_test PRIVATE src)
target_link_libraries(pan_layout_dialog_size_test PRIVATE
    Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(pan_layout_dialog_size_test PROPERTIES AUTOMOC ON)
add_test(NAME pan_layout_dialog_size_test COMMAND pan_layout_dialog_size_test)
set_tests_properties(pan_layout_dialog_size_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(spectrum_overlay_wheel_guard_test
    tests/spectrum_overlay_wheel_guard_test.cpp
    src/gui/SpectrumOverlayWheelGuard.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>   # GuardedSlider.h (ControlsLock coverage)
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(spectrum_overlay_wheel_guard_test PRIVATE src)
target_link_libraries(spectrum_overlay_wheel_guard_test PRIVATE
    Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(spectrum_overlay_wheel_guard_test PROPERTIES AUTOMOC ON)
add_test(NAME spectrum_overlay_wheel_guard_test
         COMMAND spectrum_overlay_wheel_guard_test)
set_tests_properties(spectrum_overlay_wheel_guard_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(spectrum_overlay_band_highlight_test
    tests/spectrum_overlay_band_highlight_test.cpp
    $<TARGET_OBJECTS:aether_test_spectrum_overlay_menu>
    src/gui/FrontEndOverloadIndicator.cpp
    $<TARGET_OBJECTS:aether_test_spectrum_overlay_wheel_guard>
    $<TARGET_OBJECTS:aether_test_memory_browse_panel>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_dsp_param_popup>
)
target_include_directories(spectrum_overlay_band_highlight_test PRIVATE src)
if(DEBIAN_GPU_FIX_REQUIRED)
    target_include_directories(spectrum_overlay_band_highlight_test PRIVATE
        "${DEBIAN_PRIVATE_INC}"
        "${DEBIAN_PRIVATE_INC}/QtGui"
    )
endif()
if(QT_FRAMEWORK_PRIVATE_INC)
    target_include_directories(spectrum_overlay_band_highlight_test PRIVATE
        "${QT_FRAMEWORK_PRIVATE_INC}"
        "${QT_FRAMEWORK_PRIVATE_INC}/QtGui"
    )
endif()
target_link_libraries(spectrum_overlay_band_highlight_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test
)
if(TARGET Qt6::GuiPrivate)
    target_link_libraries(spectrum_overlay_band_highlight_test PRIVATE Qt6::GuiPrivate)
endif()
set_target_properties(spectrum_overlay_band_highlight_test PROPERTIES AUTOMOC ON)
add_test(NAME spectrum_overlay_band_highlight_test
         COMMAND spectrum_overlay_band_highlight_test)
set_tests_properties(spectrum_overlay_band_highlight_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Mouse events ignored by overlay descendants stop at the floating panel,
# including rebuilt Band/XVTR panels. Socket-free QWidget parent records leaks.
add_executable(spectrum_overlay_mouse_boundary_test
    tests/spectrum_overlay_mouse_boundary_test.cpp
    $<TARGET_OBJECTS:aether_test_spectrum_overlay_menu>
    src/gui/FrontEndOverloadIndicator.cpp
    $<TARGET_OBJECTS:aether_test_spectrum_overlay_wheel_guard>
    $<TARGET_OBJECTS:aether_test_memory_browse_panel>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_dsp_param_popup>
)
target_include_directories(spectrum_overlay_mouse_boundary_test PRIVATE src tests)
if(DEBIAN_GPU_FIX_REQUIRED)
    target_include_directories(spectrum_overlay_mouse_boundary_test PRIVATE
        "${DEBIAN_PRIVATE_INC}"
        "${DEBIAN_PRIVATE_INC}/QtGui"
    )
endif()
if(QT_FRAMEWORK_PRIVATE_INC)
    target_include_directories(spectrum_overlay_mouse_boundary_test PRIVATE
        "${QT_FRAMEWORK_PRIVATE_INC}"
        "${QT_FRAMEWORK_PRIVATE_INC}/QtGui"
    )
endif()
target_link_libraries(spectrum_overlay_mouse_boundary_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test
)
if(TARGET Qt6::GuiPrivate)
    target_link_libraries(spectrum_overlay_mouse_boundary_test PRIVATE Qt6::GuiPrivate)
endif()
set_target_properties(spectrum_overlay_mouse_boundary_test PROPERTIES AUTOMOC ON)
add_test(NAME spectrum_overlay_mouse_boundary_test
         COMMAND spectrum_overlay_mouse_boundary_test)
set_tests_properties(spectrum_overlay_mouse_boundary_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

# The overlay DAX button stays hidden across expand/collapse on a radio with no
# DAX plane (updateLayout() used to re-show it). Same link set and shape as
# spectrum_overlay_band_highlight_test above.
add_executable(spectrum_overlay_dax_availability_test
    tests/spectrum_overlay_dax_availability_test.cpp
    $<TARGET_OBJECTS:aether_test_spectrum_overlay_menu>
    src/gui/FrontEndOverloadIndicator.cpp
    $<TARGET_OBJECTS:aether_test_spectrum_overlay_wheel_guard>
    $<TARGET_OBJECTS:aether_test_memory_browse_panel>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_dsp_param_popup>
)
target_include_directories(spectrum_overlay_dax_availability_test PRIVATE src)
if(DEBIAN_GPU_FIX_REQUIRED)
    target_include_directories(spectrum_overlay_dax_availability_test PRIVATE
        "${DEBIAN_PRIVATE_INC}"
        "${DEBIAN_PRIVATE_INC}/QtGui"
    )
endif()
if(QT_FRAMEWORK_PRIVATE_INC)
    target_include_directories(spectrum_overlay_dax_availability_test PRIVATE
        "${QT_FRAMEWORK_PRIVATE_INC}"
        "${QT_FRAMEWORK_PRIVATE_INC}/QtGui"
    )
endif()
target_link_libraries(spectrum_overlay_dax_availability_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test
)
if(TARGET Qt6::GuiPrivate)
    target_link_libraries(spectrum_overlay_dax_availability_test PRIVATE Qt6::GuiPrivate)
endif()
set_target_properties(spectrum_overlay_dax_availability_test PROPERTIES AUTOMOC ON)
add_test(NAME spectrum_overlay_dax_availability_test
         COMMAND spectrum_overlay_dax_availability_test)
set_tests_properties(spectrum_overlay_dax_availability_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# SmartSDR 4.3 Noise Floor Range (#6656): request validation, the Flex
# declaration and wire text, pan status decode, RadioModel admission and the
# Display-menu slider. Recording command sinks only; no sockets, radio or TX.
add_executable(noise_floor_range_test
    tests/noise_floor_range_test.cpp
    $<TARGET_OBJECTS:aether_test_spectrum_overlay_menu>
    src/gui/FrontEndOverloadIndicator.cpp
    $<TARGET_OBJECTS:aether_test_spectrum_overlay_wheel_guard>
    $<TARGET_OBJECTS:aether_test_memory_browse_panel>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_dsp_param_popup>
)
target_include_directories(noise_floor_range_test PRIVATE src tests)
if(DEBIAN_GPU_FIX_REQUIRED)
    target_include_directories(noise_floor_range_test PRIVATE
        "${DEBIAN_PRIVATE_INC}"
        "${DEBIAN_PRIVATE_INC}/QtGui"
    )
endif()
if(QT_FRAMEWORK_PRIVATE_INC)
    target_include_directories(noise_floor_range_test PRIVATE
        "${QT_FRAMEWORK_PRIVATE_INC}"
        "${QT_FRAMEWORK_PRIVATE_INC}/QtGui"
    )
endif()
target_link_libraries(noise_floor_range_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test
)
if(TARGET Qt6::GuiPrivate)
    target_link_libraries(noise_floor_range_test PRIVATE Qt6::GuiPrivate)
endif()
set_target_properties(noise_floor_range_test PROPERTIES AUTOMOC ON)
add_test(NAME noise_floor_range_test COMMAND noise_floor_range_test)
set_tests_properties(noise_floor_range_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# SmartSDR 4.3 waveform container environments (#6947): request validation, the
# Flex capability and wire text, env=/restarted decode, RadioModel's apply
# sequence and the Environment editor. Recording sinks and injected status only:
# no sockets, radio or TX.
add_executable(waveform_env_control_test
    tests/waveform_env_control_test.cpp
    src/gui/WaveformEnvironmentDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
)
target_include_directories(waveform_env_control_test PRIVATE src tests)
target_link_libraries(waveform_env_control_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test
)
set_target_properties(waveform_env_control_test PROPERTIES AUTOMOC ON)
add_test(NAME waveform_env_control_test COMMAND waveform_env_control_test)
set_tests_properties(waveform_env_control_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# AetherGPS install state shared by the AetherGPS window and the Waveforms
# window: one wait-for-the-list state per radio, and every window hearing
# when any upload ends. Injected waveform status and a RadioModel with no
# backend; no sockets, radio or TX.
add_executable(aethergps_tools_test
    tests/aethergps_tools_test.cpp
    src/gui/AetherGpsTools.cpp
    src/gui/WaveformEnvironmentDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
)
target_include_directories(aethergps_tools_test PRIVATE src tests)
target_link_libraries(aethergps_tools_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test
)
set_target_properties(aethergps_tools_test PROPERTIES AUTOMOC ON)
add_test(NAME aethergps_tools_test COMMAND aethergps_tools_test)
set_tests_properties(aethergps_tools_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# SmartSDR 4.3 NTP time sources (#6953): validation, Flex capability and wire
# text, `ntp_sources` decode, the subscription, the remove-and-create edit and
# the Radio Setup Time page. Recording sinks and injected status; no socket.
add_executable(ntp_sources_test
    tests/ntp_sources_test.cpp
    $<TARGET_OBJECTS:aether_test_ntp_sources_page>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
)
target_include_directories(ntp_sources_test PRIVATE src tests)
target_link_libraries(ntp_sources_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test
)
set_target_properties(ntp_sources_test PROPERTIES AUTOMOC ON)
add_test(NAME ntp_sources_test COMMAND ntp_sources_test)
set_tests_properties(ntp_sources_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# AntennaChoiceGate.h: when the RX/TX antenna menus refuse instead of offering
# invented ANT1/ANT2. Header-only predicate, no Qt.
add_executable(antenna_choice_gate_test tests/antenna_choice_gate_test.cpp)
target_include_directories(antenna_choice_gate_test PRIVATE src)
add_test(NAME antenna_choice_gate_test COMMAND antenna_choice_gate_test)

# What a REFUSED "Auto" tick leaves on the checkbox's accessible description and
# tooltip, and what a later successful arm has to take back off it (#5817). Same
# shape as spectrum_overlay_band_highlight_test above -- widget only, a plain
# QWidget parent, offscreen, no MainWindow and no backend.
add_executable(spectrum_overlay_auto_rf_gain_refusal_test
    tests/spectrum_overlay_auto_rf_gain_refusal_test.cpp
    $<TARGET_OBJECTS:aether_test_spectrum_overlay_menu>
    src/gui/FrontEndOverloadIndicator.cpp
    $<TARGET_OBJECTS:aether_test_spectrum_overlay_wheel_guard>
    $<TARGET_OBJECTS:aether_test_memory_browse_panel>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_dsp_param_popup>
)
target_include_directories(spectrum_overlay_auto_rf_gain_refusal_test PRIVATE src)
if(DEBIAN_GPU_FIX_REQUIRED)
    target_include_directories(spectrum_overlay_auto_rf_gain_refusal_test PRIVATE
        "${DEBIAN_PRIVATE_INC}"
        "${DEBIAN_PRIVATE_INC}/QtGui"
    )
endif()
if(QT_FRAMEWORK_PRIVATE_INC)
    target_include_directories(spectrum_overlay_auto_rf_gain_refusal_test PRIVATE
        "${QT_FRAMEWORK_PRIVATE_INC}"
        "${QT_FRAMEWORK_PRIVATE_INC}/QtGui"
    )
endif()
target_link_libraries(spectrum_overlay_auto_rf_gain_refusal_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test
)
if(TARGET Qt6::GuiPrivate)
    target_link_libraries(spectrum_overlay_auto_rf_gain_refusal_test PRIVATE Qt6::GuiPrivate)
endif()
set_target_properties(spectrum_overlay_auto_rf_gain_refusal_test PROPERTIES AUTOMOC ON)
add_test(NAME spectrum_overlay_auto_rf_gain_refusal_test
         COMMAND spectrum_overlay_auto_rf_gain_refusal_test)
set_tests_properties(spectrum_overlay_auto_rf_gain_refusal_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(device_diagnostics_test
    tests/device_diagnostics_test.cpp
)
target_include_directories(device_diagnostics_test PRIVATE src)
target_link_libraries(device_diagnostics_test PRIVATE Qt6::Core)
add_test(NAME device_diagnostics_test COMMAND device_diagnostics_test)

add_executable(midi_settings_test
    tests/midi_settings_test.cpp
    src/core/MidiSettings.cpp
)
target_compile_definitions(midi_settings_test PRIVATE HAVE_MIDI)

if (USE_SYSTEM_RTMIDI)
    target_link_libraries(midi_settings_test PRIVATE PkgConfig::rtmidi)
else()
    target_include_directories(midi_settings_test PRIVATE third_party/rtmidi)
endif()
target_include_directories(midi_settings_test PRIVATE src)
target_link_libraries(midi_settings_test PRIVATE Qt6::Core)
add_test(NAME midi_settings_test COMMAND midi_settings_test)

add_executable(midi_relative_cc_decoder_test
    tests/midi_relative_cc_decoder_test.cpp
)
target_include_directories(midi_relative_cc_decoder_test PRIVATE src)
add_test(NAME midi_relative_cc_decoder_test COMMAND midi_relative_cc_decoder_test)

# Ulanzi Dial — Control Mapping on CanonWindow: fixed size, Return never
# resets the pills, the status line follows the dial, named controls, and
# every close destroys it. No backend or device; no socket.
add_executable(ulanzi_dial_mapper_dialog_test
    tests/ulanzi_dial_mapper_dialog_test.cpp
    src/gui/UlanziDialMapperDialog.cpp
    src/gui/ControlActionRegistry.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(ulanzi_dial_mapper_dialog_test PRIVATE src tests)
target_link_libraries(ulanzi_dial_mapper_dialog_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test)
add_test(NAME ulanzi_dial_mapper_dialog_test COMMAND ulanzi_dial_mapper_dialog_test)
set_tests_properties(ulanzi_dial_mapper_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(ulanzi_chord_decoder_test
    tests/ulanzi_chord_decoder_test.cpp
    src/core/UlanziChordDecoder.cpp
)
target_include_directories(ulanzi_chord_decoder_test PRIVATE src)
target_link_libraries(ulanzi_chord_decoder_test PRIVATE Qt6::Core)
add_test(NAME ulanzi_chord_decoder_test COMMAND ulanzi_chord_decoder_test)

if(APPLE)
    # Socket-free: inject the native arrival callback, then retire the watcher
    # before Qt delivers it. No HID device is opened; skip if a dial is present.
    add_executable(ulanzi_macos_presence_lifetime_test
        tests/ulanzi_macos_presence_lifetime_test.cpp
        src/core/UlanziDialMacOSManager.cpp
        src/core/UlanziDialMacOSManager.h
        src/core/UlanziChordDecoder.cpp
    )
    target_include_directories(ulanzi_macos_presence_lifetime_test PRIVATE src)
    target_link_libraries(ulanzi_macos_presence_lifetime_test PRIVATE
        Qt6::Core "-framework IOKit" "-framework CoreFoundation")
    add_test(NAME ulanzi_macos_presence_lifetime_test COMMAND ulanzi_macos_presence_lifetime_test)
    set_tests_properties(ulanzi_macos_presence_lifetime_test PROPERTIES SKIP_RETURN_CODE 77)
endif()

add_executable(ulanzi_mapping_migration_test
    tests/ulanzi_mapping_migration_test.cpp
    src/core/UlanziDialMappings.cpp
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_settings>
)
target_include_directories(ulanzi_mapping_migration_test PRIVATE src tests)
# The drift assertion parses the wheel-action else-if chain out of
# MainWindow_Controllers.cpp at run time, so it needs to find the source tree
# from wherever ctest runs it.
target_compile_definitions(ulanzi_mapping_migration_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ulanzi_mapping_migration_test PRIVATE Qt6::Core)
add_test(NAME ulanzi_mapping_migration_test COMMAND ulanzi_mapping_migration_test)

add_executable(transmit_model_test
    tests/transmit_model_test.cpp
)
target_include_directories(transmit_model_test PRIVATE src)
target_link_libraries(transmit_model_test PRIVATE aethercore Qt6::Core)
if(UNIX)
    target_link_libraries(transmit_model_test PRIVATE pthread)
endif()
add_test(NAME transmit_model_test COMMAND transmit_model_test)

add_executable(transmit_inhibit_policy_test
    tests/transmit_inhibit_policy_test.cpp
)
target_include_directories(transmit_inhibit_policy_test PRIVATE src)
target_link_libraries(transmit_inhibit_policy_test PRIVATE Qt6::Core)
add_test(NAME transmit_inhibit_policy_test COMMAND transmit_inhibit_policy_test)

add_executable(kiwi_sdr_tx_mute_policy_test
    tests/kiwi_sdr_tx_mute_policy_test.cpp
    # The resume hold's presentation-holdback input is routed by
    # receivePresentationExternalKiwiDelayMs(); pinned against the real one.
    src/core/ReceivePresentationSync.cpp
)
target_include_directories(kiwi_sdr_tx_mute_policy_test PRIVATE src)
target_link_libraries(kiwi_sdr_tx_mute_policy_test PRIVATE Qt6::Core)
add_test(NAME kiwi_sdr_tx_mute_policy_test COMMAND kiwi_sdr_tx_mute_policy_test)
add_executable(host_voice_chain_policy_test
    tests/host_voice_chain_policy_test.cpp
)
target_include_directories(host_voice_chain_policy_test PRIVATE src)
add_test(NAME host_voice_chain_policy_test COMMAND host_voice_chain_policy_test)

# One owner per transmit voice function, as full tables, and the mode/source
# gate it uses. Header-only policy and QString; no aethercore, no socket.
add_executable(tx_processing_policy_test tests/tx_processing_policy_test.cpp)
target_include_directories(tx_processing_policy_test PRIVATE src)
target_link_libraries(tx_processing_policy_test PRIVATE Qt6::Core)
add_test(NAME tx_processing_policy_test COMMAND tx_processing_policy_test)

add_executable(tx_voice_mode_gate_test tests/tx_voice_mode_gate_test.cpp)
target_include_directories(tx_voice_mode_gate_test PRIVATE src)
target_link_libraries(tx_voice_mode_gate_test PRIVATE Qt6::Core)
add_test(NAME tx_voice_mode_gate_test COMMAND tx_voice_mode_gate_test)

# The per-radio TxProcessing document: ranges, defaults off and the store rules,
# on a private settings profile. No socket, no radio.
add_executable(tx_processing_settings_test
    tests/tx_processing_settings_test.cpp
    src/core/TxProcessingSettings.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_async_log_writer>)
target_include_directories(tx_processing_settings_test PRIVATE src tests)
target_link_libraries(tx_processing_settings_test PRIVATE Qt6::Core)
add_test(NAME tx_processing_settings_test COMMAND tx_processing_settings_test)

# #7711: a mic-state movement before the first compressor->PROC mirror tick
# must not switch the strip's saved compressor off; NOR/DX/DX+ reach it, and a
# reconnect keeps a strip choice made while away. Real TransmitModel and
# ClientComp; no socket, no radio.
add_executable(host_voice_chain_proc_sync_test
    tests/host_voice_chain_proc_sync_test.cpp
)
target_include_directories(host_voice_chain_proc_sync_test PRIVATE src)
target_link_libraries(host_voice_chain_proc_sync_test PRIVATE
    aethercore Qt6::Core Qt6::Test)
add_test(NAME host_voice_chain_proc_sync_test COMMAND host_voice_chain_proc_sync_test)

# #5611: the graphic EQ's own state round-trips through the EqApplet settings
# object, restores without a command, and derives ClientEq ownership. Model and
# a private settings profile only; no socket, no radio.
add_executable(graphic_eq_persistence_test tests/graphic_eq_persistence_test.cpp)
target_include_directories(graphic_eq_persistence_test PRIVATE src tests)
target_link_libraries(graphic_eq_persistence_test PRIVATE
    aethercore Qt6::Core Qt6::Test)
add_test(NAME graphic_eq_persistence_test COMMAND graphic_eq_persistence_test)

add_executable(connect_state_policy_test
    tests/connect_state_policy_test.cpp
)
target_include_directories(connect_state_policy_test PRIVATE src)
add_test(NAME connect_state_policy_test COMMAND connect_state_policy_test)

# The same field, through RadioModel and radioSnapshot rather than through the
# policy header — a pure test cannot prove the model feeds the policy the right
# lifecycle (#5416 review).
#
# Socket-free: inject attempt state through the model's existing test access,
# exercise its real cancellation/error handlers, and call the bridge dispatcher
# directly. No connectToRadio, transport, listener, discovery, or radio peer.
add_executable(connect_state_model_test
    tests/connect_state_model_test.cpp
)
target_include_directories(connect_state_model_test PRIVATE src tests)
target_link_libraries(connect_state_model_test PRIVATE
    aethercore Qt6::Core Qt6::Network
)
add_test(NAME connect_state_model_test COMMAND connect_state_model_test)
add_executable(hl2_overload_policy_test
    tests/hl2_overload_policy_test.cpp
)
target_include_directories(hl2_overload_policy_test PRIVATE src)
add_test(NAME hl2_overload_policy_test COMMAND hl2_overload_policy_test)
# Pre-DDC overload flag paired with WDSP's post-DDC
# RXA_ADC_PK. Header-only and Qt-free, like the overload policy above and for
# the same reason — the interesting branches need a saturated converter, which
# no test can arrange.
add_executable(hl2_adc_pairing_test
    tests/hl2_adc_pairing_test.cpp
)
target_include_directories(hl2_adc_pairing_test PRIVATE src)
add_test(NAME hl2_adc_pairing_test COMMAND hl2_adc_pairing_test)

# The same pairing, at the seam rather than as a table. adcPairing() is pure and
# hl2_adc_pairing_test covers it exhaustively; what that cannot cover is WHEN
# Hl2Backend's sampling argument changes relative to when Hl2RxDsp actually
# stops and starts sampling, because the flags are set synchronously and the
# mute they imply rides a queued connection. This drives a real Hl2RxDsp across
# that window, so it needs the core library and an event loop.
add_executable(hl2_adc_sampling_seam_test
    tests/hl2_adc_sampling_seam_test.cpp
)
target_include_directories(hl2_adc_sampling_seam_test PRIVATE src)
target_link_libraries(hl2_adc_sampling_seam_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME hl2_adc_sampling_seam_test COMMAND hl2_adc_sampling_seam_test)
add_executable(hl2_dsp_setup_policy_test
    tests/hl2_dsp_setup_policy_test.cpp
)
target_include_directories(hl2_dsp_setup_policy_test PRIVATE src)
add_test(NAME hl2_dsp_setup_policy_test COMMAND hl2_dsp_setup_policy_test)
add_executable(psk_beacon_level_policy_test
    tests/psk_beacon_level_policy_test.cpp
)
target_include_directories(psk_beacon_level_policy_test PRIVATE src)
add_test(NAME psk_beacon_level_policy_test COMMAND psk_beacon_level_policy_test)

add_executable(hl2_tx_level_policy_test
    tests/hl2_tx_level_policy_test.cpp
)
target_include_directories(hl2_tx_level_policy_test PRIVATE src)
add_test(NAME hl2_tx_level_policy_test COMMAND hl2_tx_level_policy_test)

# Pure and sample-counted: links nothing, so it cannot starve like the
# modulator cases in hl2_txdsp_test.
add_executable(hl2_tx_alc_test
    tests/hl2_tx_alc_test.cpp
)
target_include_directories(hl2_tx_alc_test PRIVATE src)
add_test(NAME hl2_tx_alc_test COMMAND hl2_tx_alc_test)

# PureSignal's control loop, driven tick by tick, and the 0x0a/DDC facts it
# relies on. Socket-free; also drives a real, unkeyed TXA channel offline.
add_executable(hl2_puresignal_test
    tests/hl2_puresignal_test.cpp
)
target_include_directories(hl2_puresignal_test PRIVATE src)
target_link_libraries(hl2_puresignal_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_puresignal_test COMMAND hl2_puresignal_test)

# Private disk profile, child-process restart, injected link edges and applet
# error presentation. MetisClient is never started: no socket or peer.
add_executable(hl2_puresignal_state_test tests/hl2_puresignal_state_test.cpp
    src/gui/PureSignalApplet.cpp $<TARGET_OBJECTS:aether_test_drag_value_popup> $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed> $<TARGET_OBJECTS:aether_test_resources>)
target_include_directories(hl2_puresignal_state_test PRIVATE src tests)
target_link_libraries(hl2_puresignal_state_test PRIVATE aethercore Qt6::Widgets)
add_test(NAME hl2_puresignal_state_test COMMAND hl2_puresignal_state_test)


add_executable(hl2_dsp_readback_test
    tests/hl2_dsp_readback_test.cpp
)
target_include_directories(hl2_dsp_readback_test PRIVATE src)
target_link_libraries(hl2_dsp_readback_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_dsp_readback_test COMMAND hl2_dsp_readback_test)

# dspChains() answers from cache and never waits on the I/O thread (#7164);
# a stale publish cannot land over a withdrawal. Socket-free, nothing keyed.
add_executable(hl2_dspchains_cache_test
    tests/hl2_dspchains_cache_test.cpp
)
target_include_directories(hl2_dspchains_cache_test PRIVATE src tests)
target_link_libraries(hl2_dspchains_cache_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_dspchains_cache_test COMMAND hl2_dspchains_cache_test)

# The bridge half of the same read-back: `get dsp` and `get dsp … backend` must
# answer from one object, because assert_state and wait_for only ever issue the
# property form (#5401 review). Socket-free — the line dispatcher is called
# directly against a stand-in backend; no QLocalServer is created, no radio is
# contacted, and the stub cannot key.
add_executable(automation_dsp_backend_readback_test
    tests/automation_dsp_backend_readback_test.cpp
)
target_include_directories(automation_dsp_backend_readback_test PRIVATE src tests)
# aetherdesktop_support (where AutomationServer.cpp lives) is added by the
# AETHER_AUTOMATION_SERVER_TESTS loop below.
target_link_libraries(automation_dsp_backend_readback_test PRIVATE
    aethercore Qt6::Core Qt6::Network
)
add_test(NAME automation_dsp_backend_readback_test
         COMMAND automation_dsp_backend_readback_test)
# Bridge `pan close` names why a close was refused (#7583): the HL2's real
# capability record, keyed, against an injected backend; the line dispatcher
# is called directly. No QLocalServer, no radio, and the stub cannot key.
add_executable(automation_pan_close_reason_test
    tests/automation_pan_close_reason_test.cpp
)
target_include_directories(automation_pan_close_reason_test PRIVATE src tests)
# aetherdesktop_support is added by the AETHER_AUTOMATION_SERVER_TESTS loop below.
target_link_libraries(automation_pan_close_reason_test PRIVATE
    aethercore Qt6::Core Qt6::Network
)
add_test(NAME automation_pan_close_reason_test
         COMMAND automation_pan_close_reason_test)
# Ordinary RX lifecycle through production model/backend bindings and an
# injected command/reply sink. No sockets, firmware peer, DSP or USB access.
add_executable(backend_slice_lifecycle_test tests/backend_slice_lifecycle_test.cpp)
target_include_directories(backend_slice_lifecycle_test PRIVATE src tests)
target_link_libraries(backend_slice_lifecycle_test PRIVATE
    aethercore Qt6::Core Qt6::Test
)
add_test(NAME backend_slice_lifecycle_test COMMAND backend_slice_lifecycle_test)
# Socket-free lifecycle replies, independent state observations and protocol
# handlers. No listener, radio peer, physical receiver or transmitter is used.
add_executable(slice_lifecycle_routing_test tests/slice_lifecycle_routing_test.cpp)
target_include_directories(slice_lifecycle_routing_test PRIVATE src tests)
target_link_libraries(slice_lifecycle_routing_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME slice_lifecycle_routing_test COMMAND slice_lifecycle_routing_test)
# Socket-free bridge diagnostics: injected backend and meter model, no server/peer.
add_executable(automation_persist_diagnostics_test tests/automation_persist_diagnostics_test.cpp)
target_include_directories(automation_persist_diagnostics_test PRIVATE src tests)
target_link_libraries(automation_persist_diagnostics_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME automation_persist_diagnostics_test COMMAND automation_persist_diagnostics_test)
# Socket-free HL2 gain persistence: boardMaxRx bypasses discovery; the test
# never pumps events and cancels DSP setup before it can start Metis UDP.
add_executable(hl2_gain_restore_test tests/hl2_gain_restore_test.cpp)
target_include_directories(hl2_gain_restore_test PRIVATE src tests)
target_link_libraries(hl2_gain_restore_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_gain_restore_test COMMAND hl2_gain_restore_test)
# A receive-only HL2 (aetherd) builds no transmit chain on connect and declares
# txPowerMaxWatts 0; the transmit-capable backend builds it and declares 5 W.
# Same socket-free harness as above.
add_executable(hl2_rx_only_tx_chain_test tests/hl2_rx_only_tx_chain_test.cpp)
target_include_directories(hl2_rx_only_tx_chain_test PRIVATE src tests)
target_link_libraries(hl2_rx_only_tx_chain_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_rx_only_tx_chain_test COMMAND hl2_rx_only_tx_chain_test)
# AETHER_AUTOMATION_NO_TX closes the HL2's own transmit gate as well as the
# bridge's. Constructed backend only — no socket, no DSP, nothing keyed.
add_executable(hl2_automation_no_tx_gate_test tests/hl2_automation_no_tx_gate_test.cpp)
target_include_directories(hl2_automation_no_tx_gate_test PRIVATE src tests)
target_link_libraries(hl2_automation_no_tx_gate_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_automation_no_tx_gate_test COMMAND hl2_automation_no_tx_gate_test)
# An HL2 with its gate open refuses MOX, TUNE, TCI, CW PTT and a CW key in every
# receive-only mode it declares. Production backend, no socket, nothing keyed.
add_executable(hl2_receive_only_mode_key_test tests/hl2_receive_only_mode_key_test.cpp)
target_include_directories(hl2_receive_only_mode_key_test PRIVATE src tests)
target_link_libraries(hl2_receive_only_mode_key_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME hl2_receive_only_mode_key_test COMMAND hl2_receive_only_mode_key_test)
# What an HL2 comes back with after a restart, through the operator's setters
# and the production store/load: every offered mode with its passband, the last
# band, per-band drive and LNA gain, a second receiver's own passband; and two
# radios (by MAC) in one profile. Socket-free: connectRadio() runs, but
# MetisClient::start() returns through a test stand-in before its bind, and the
# link edge is injected; each session checks that no socket is held. Never keys.
add_executable(hl2_persist_restart_test tests/hl2_persist_restart_test.cpp)
target_include_directories(hl2_persist_restart_test PRIVATE src tests)
target_link_libraries(hl2_persist_restart_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME hl2_persist_restart_test COMMAND hl2_persist_restart_test)
# Transmit on receiver B across a same-radio reconnect that opens only A at the
# connect: the modulator's mode and the TX NCO must follow B once the replay
# reopens it. Socket-free (Hl2PersistHarness.h); never keys.
add_executable(hl2_tx_mode_reconnect_test tests/hl2_tx_mode_reconnect_test.cpp)
target_include_directories(hl2_tx_mode_reconnect_test PRIVATE src tests)
target_link_libraries(hl2_tx_mode_reconnect_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME hl2_tx_mode_reconnect_test COMMAND hl2_tx_mode_reconnect_test)
add_executable(hl2_persist_two_radios_test tests/hl2_persist_two_radios_test.cpp)
target_include_directories(hl2_persist_two_radios_test PRIVATE src tests)
target_link_libraries(hl2_persist_two_radios_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME hl2_persist_two_radios_test COMMAND hl2_persist_two_radios_test)
# Which automatic RF gain law a connect installs: applyRestoredState() and the
# constructor must install the same one. Socket-free: link edges, telemetry and
# bandscope blocks go in through MetisClient's own signals on a backend that
# never calls connectRadio(), so no DSP opens and no UDP starts. It shows the
# backend ASKS for the bandscope gate, not that a radio answers.
add_executable(hl2_auto_gain_law_test tests/hl2_auto_gain_law_test.cpp)
target_include_directories(hl2_auto_gain_law_test PRIVATE src tests)
target_link_libraries(hl2_auto_gain_law_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_auto_gain_law_test COMMAND hl2_auto_gain_law_test)
# The age gate of the ADC pairing as Hl2Backend::healthSnapshot() applies it:
# a held slice peak on either side of kSliceStaleMs. Socket-free: the link edge
# and telemetry go in through MetisClient's own signals, receiver 0 gets a real
# Hl2RxDsp fed by hand, and the snapshot is read at a chosen instant.
add_executable(hl2_adc_age_gate_test tests/hl2_adc_age_gate_test.cpp)
target_include_directories(hl2_adc_age_gate_test PRIVATE src tests)
target_link_libraries(hl2_adc_age_gate_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME hl2_adc_age_gate_test COMMAND hl2_adc_age_gate_test)
# Socket-free HL2 panadapter-limit DECLARATIONS: the span shape, the four
# discrete rates, the dBm axis and radioOwnsDbmScale (false: no command plane,
# the auto-floor gate open through absolute bins). The span
# floor and rate set, the shared span, and the uncalibrated dBm axis — each
# asserted against the constant or predicate production reads, never a copy.
# Constructs a backend and reads capabilities(); binds nothing and connects
# nothing. It is a separate target from the rest because the fixture the HL2
# seam contract used to live in is retired (see the commented block above) and
# a declaration must not be pinned only inside something that does not build.
add_executable(hl2_pan_limits_declaration_test tests/hl2_pan_limits_declaration_test.cpp)
target_include_directories(hl2_pan_limits_declaration_test PRIVATE src tests)
target_link_libraries(hl2_pan_limits_declaration_test PRIVATE aethercore Qt6::Core)
# AETHER_SOURCE_DIR: the #5750 section also reads MainWindow*/SpectrumWidget
# source for the call-site contracts no linked target can observe.
target_compile_definitions(hl2_pan_limits_declaration_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME hl2_pan_limits_declaration_test COMMAND hl2_pan_limits_declaration_test)
# Socket-free HL2 FM-control DECLARATIONS: the repeater duplex offset it does
# not have (hasFmRepeaterOffset was INHERITED true, and the two backend verbs
# behind it are no-op virtuals this backend never overrides) and the CTCSS
# encode it cannot perform (fmTonePresentation was declared Legacy, the value
# that OFFERS ctcss_tx, on a radio that declares FM receive-only). Asserted
# against receiveOnlyModes and legacyFmToneModes() -- production, not a copy.
# Separate target for the same reason as the line above: the fixture that would
# have carried an HL2 seam assertion is retired, and a declaration must not be
# pinned only inside something that does not build.
add_executable(hl2_fm_controls_declaration_test tests/hl2_fm_controls_declaration_test.cpp)
target_include_directories(hl2_fm_controls_declaration_test PRIVATE src tests)
target_link_libraries(hl2_fm_controls_declaration_test PRIVATE aethercore Qt6::Core)
# fmTonePresentation's struct default is Hidden as well, so no constructed
# backend can tell a STATED Hidden from an inherited one. The target reads the
# statement out of Hl2Backend.cpp instead, which needs the repo root.
target_compile_definitions(hl2_fm_controls_declaration_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME hl2_fm_controls_declaration_test COMMAND hl2_fm_controls_declaration_test)
# The two HL2 mode vocabularies and the containment between them. Separate
# target for the same reason as the one above: the fake-radio fixture that would
# have carried a seam assertion is retired, and a declaration must not be pinned
# only inside something that does not build.
add_executable(hl2_mode_vocabulary_test tests/hl2_mode_vocabulary_test.cpp)
target_include_directories(hl2_mode_vocabulary_test PRIVATE src tests)
target_link_libraries(hl2_mode_vocabulary_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_mode_vocabulary_test COMMAND hl2_mode_vocabulary_test)
# HL2 spots stay in this client: alwaysUseClientSideSpots must be true, or
# every DX-cluster/RBN/WSJT-X/POTA/manual spot is sent as `spot add` wire text
# that RadioModel::sendCmd drops for want of a command plane, and none is ever
# drawn. Separate target for the same reason as the lines above: the fixture
# that would have carried an HL2 seam assertion is retired.
add_executable(hl2_client_side_spots_declaration_test tests/hl2_client_side_spots_declaration_test.cpp)
target_include_directories(hl2_client_side_spots_declaration_test PRIVATE src tests)
target_link_libraries(hl2_client_side_spots_declaration_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_client_side_spots_declaration_test COMMAND hl2_client_side_spots_declaration_test)
add_executable(receive_only_client_side_spots_test tests/receive_only_client_side_spots_test.cpp)
target_include_directories(receive_only_client_side_spots_test PRIVATE src tests)
target_link_libraries(receive_only_client_side_spots_test PRIVATE aethercore Qt6::Core)
add_test(NAME receive_only_client_side_spots_test COMMAND receive_only_client_side_spots_test)
add_executable(hl2_band_memory_test
    tests/hl2_band_memory_test.cpp
)
target_include_directories(hl2_band_memory_test PRIVATE src)
add_test(NAME hl2_band_memory_test COMMAND hl2_band_memory_test)
# HL2 stream-free telemetry poll cadence -- pure header policy, no Qt, no socket.
add_executable(hl2_telemetry_cadence_test
    tests/hl2_telemetry_cadence_test.cpp
)
target_include_directories(hl2_telemetry_cadence_test PRIVATE src)
add_test(NAME hl2_telemetry_cadence_test COMMAND hl2_telemetry_cadence_test)

# The tick/mirror ALIASING the cadence rule cannot catch on its own: a counter
# mirrored at 1 Hz, sampled by a 1 Hz tick, reports a healthy stream as stalled.
# Pure, no Qt -- it replays a publish/tick trace, and keeps the OLD predicate as
# a negative control so the trace is proved to discriminate rather than assumed
# to.
add_executable(hl2_link_state_alias_test
    tests/hl2_link_state_alias_test.cpp
)
target_include_directories(hl2_link_state_alias_test PRIVATE src)
add_test(NAME hl2_link_state_alias_test COMMAND hl2_link_state_alias_test)

# telemetrySource policy + the health-snapshot merge, as pure functions both
# call sites use. Truth table rather than a scenario: the row exists to tell two
# states apart, so a test seeing only one answer proves nothing.
add_executable(hl2_telemetry_source_test tests/hl2_telemetry_source_test.cpp)
target_include_directories(hl2_telemetry_source_test PRIVATE src)
target_link_libraries(hl2_telemetry_source_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME hl2_telemetry_source_test COMMAND hl2_telemetry_source_test)

# The WIRE between the cadence rule and the backend that must ask it. Links
# aethercore because it constructs a real Hl2Backend -- the point is that the
# BACKEND drives the service, which no service-level test can check.
add_executable(hl2_telemetry_wire_test tests/hl2_telemetry_wire_test.cpp)
target_include_directories(hl2_telemetry_wire_test PRIVATE src tests)
target_link_libraries(hl2_telemetry_wire_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME hl2_telemetry_wire_test COMMAND hl2_telemetry_wire_test)

# HL2 stream-free telemetry SERVICE -- must answer with no backend and no
# connection, which is the state the whole feature exists for. Needs Qt (timer)
# but no aethercore and no radio.
#
# SOCKET-FREE, and by construction rather than by care: it never gives the
# service a target, and with no target and the broadcast fallback off the
# poller sends nothing. Nothing is bound, nothing is sent, and no peer exists.
add_executable(hl2_telemetry_service_test
    tests/hl2_telemetry_service_test.cpp
    src/core/backends/hl2/Hl2TelemetryService.cpp
    src/core/backends/OfflineHealthSource.cpp  # the registry Hl2TelemetryService.cpp declares into
    src/core/backends/hl2/Hl2TelemetryPoller.cpp
    src/core/backends/hl2/MetisProtocol.cpp
)
target_include_directories(hl2_telemetry_service_test PRIVATE src)
target_link_libraries(hl2_telemetry_service_test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME hl2_telemetry_service_test COMMAND hl2_telemetry_service_test)
# The LNA baseline/effective split. Two halves in one binary: the pure
# arithmetic (Hl2GainSplit.h, no link) and the backend behaviour that proves the
# operator's persisted number does not move (needs aethercore + Qt, and the
# TestSettingsProfile helper in tests/, exactly as hl2_gain_restore_test does).
add_executable(hl2_gain_split_test
    tests/hl2_gain_split_test.cpp
)
target_include_directories(hl2_gain_split_test PRIVATE src tests)
target_link_libraries(hl2_gain_split_test PRIVATE aethercore Qt6::Core)
add_test(NAME hl2_gain_split_test COMMAND hl2_gain_split_test)
# The automatic-gain control law. Pure function, no link at all: no Qt, no
# socket, no clock, and therefore nothing to link against.
add_executable(hl2_auto_gain_policy_test
    tests/hl2_auto_gain_policy_test.cpp
)
target_include_directories(hl2_auto_gain_policy_test PRIVATE src)
add_test(NAME hl2_auto_gain_policy_test COMMAND hl2_auto_gain_policy_test)
# The same law fed two recorded on-air legs (tests/Hl2AutoGainReplayD168.h).
# MetisProtocol.cpp for Ep4Stats::peakDbfs(); no Qt, no socket.
add_executable(hl2_auto_gain_replay_test
    tests/hl2_auto_gain_replay_test.cpp
    src/core/backends/hl2/MetisProtocol.cpp)
target_include_directories(hl2_auto_gain_replay_test PRIVATE src tests)
add_test(NAME hl2_auto_gain_replay_test COMMAND hl2_auto_gain_replay_test)
# The +48 dB legs of a second evening (tests/Hl2AutoGainReplayD245.h).
add_executable(hl2_auto_gain_replay_d245_test
    tests/hl2_auto_gain_replay_d245_test.cpp
    src/core/backends/hl2/MetisProtocol.cpp)
target_include_directories(hl2_auto_gain_replay_d245_test PRIVATE src tests)
add_test(NAME hl2_auto_gain_replay_d245_test COMMAND hl2_auto_gain_replay_d245_test)
# Both replay headers still come out of their recorded inputs
# (tests/fixtures/hl2-autogain-replay/), byte for byte.
if(PYTHON3_EXECUTABLE)
    add_test(NAME hl2_auto_gain_replay_d168_header_check
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_hl2_autogain_replay_d168.py --check)
    add_test(NAME hl2_auto_gain_replay_d245_header_check
             COMMAND ${PYTHON3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_hl2_autogain_replay_d245.py --check)
endif()
add_executable(slice_link_policy_test
    tests/slice_link_policy_test.cpp
)
target_include_directories(slice_link_policy_test PRIVATE src)
target_link_libraries(slice_link_policy_test PRIVATE Qt6::Core)
add_test(NAME slice_link_policy_test COMMAND slice_link_policy_test)

# Which two diversity slices form one receive pair (#4891).
add_executable(diversity_pair_policy_test
    tests/diversity_pair_policy_test.cpp
)
target_include_directories(diversity_pair_policy_test PRIVATE src)
target_link_libraries(diversity_pair_policy_test PRIVATE Qt6::Core)
add_test(NAME diversity_pair_policy_test COMMAND diversity_pair_policy_test)

# Container system Phase 1 tests — needs QApplication + Widgets.
add_executable(container_widget_test
    tests/container_widget_test.cpp
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    src/gui/containers/ContainerTitleBar.cpp
    src/gui/containers/ContainerWidget.cpp
    src/gui/containers/FloatingContainerWindow.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    # through ThemeManager::applyStyleSheet — pull in the manager + its
    # logging deps so the test links.  ThemeManager's compiled-in
    # seedBuiltinDefaults() means we don't need the theme resource here.
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(container_widget_test PRIVATE src)
target_link_libraries(container_widget_test PRIVATE
    Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(container_widget_test PROPERTIES AUTOMOC ON)
add_test(NAME container_widget_test COMMAND container_widget_test)
set_tests_properties(container_widget_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Mini-pan applet: scope render API, feed lifecycle driven by show/hide, and
# the Principle V single-object span persistence.  Offscreen.
add_executable(mini_pan_widget_test
    tests/mini_pan_widget_test.cpp
    src/gui/MiniPanScope.cpp
    src/gui/MiniPanApplet.cpp
    src/gui/MiniPanTrace.cpp
)
target_include_directories(mini_pan_widget_test PRIVATE src)
target_link_libraries(mini_pan_widget_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test
)
set_target_properties(mini_pan_widget_test PROPERTIES AUTOMOC ON)
add_test(NAME mini_pan_widget_test COMMAND mini_pan_widget_test)
set_tests_properties(mini_pan_widget_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# PC-audio lock contract for host-modulating backends (HL2) — needs
# QApplication + Widgets.
add_executable(hl2_pc_audio_lock_test
    tests/hl2_pc_audio_lock_test.cpp
    src/gui/TitleBar.cpp
    $<TARGET_OBJECTS:aether_test_network_diagnostics>
    src/gui/RoundedMenu.cpp
    src/gui/BrandMark.cpp
    $<TARGET_OBJECTS:aether_test_radio_tab_bar>
    src/gui/WindowCaptionButtons.cpp
    # TitleBar's dialogs (PC-audio tooltip help, message boxes) are frameless,
    # so the resizer + frameless title bar come along; ThemeManager pulls its
    # logging deps, same as container_widget_test.
    src/gui/FramelessMessageBox.cpp
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(hl2_pc_audio_lock_test PRIVATE src)
target_link_libraries(hl2_pc_audio_lock_test PRIVATE
    Qt6::Core Qt6::Widgets Qt6::Network Qt6::Test
)
set_target_properties(hl2_pc_audio_lock_test PROPERTIES AUTOMOC ON)
add_test(NAME hl2_pc_audio_lock_test COMMAND hl2_pc_audio_lock_test)
set_tests_properties(hl2_pc_audio_lock_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Title-bar headphone mute reconcile contract (#4722) — needs QApplication +
# Widgets, same dependency set as hl2_pc_audio_lock_test above.
add_executable(titlebar_headphone_mute_test
    tests/titlebar_headphone_mute_test.cpp
    src/gui/TitleBar.cpp
    $<TARGET_OBJECTS:aether_test_network_diagnostics>
    src/gui/RoundedMenu.cpp
    src/gui/BrandMark.cpp
    $<TARGET_OBJECTS:aether_test_radio_tab_bar>
    src/gui/WindowCaptionButtons.cpp
    # TitleBar's dialogs are frameless, so the resizer + frameless title bar
    # come along; ThemeManager pulls its logging deps.
    src/gui/FramelessMessageBox.cpp
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(titlebar_headphone_mute_test PRIVATE src tests)
target_link_libraries(titlebar_headphone_mute_test PRIVATE
    Qt6::Core Qt6::Widgets Qt6::Network Qt6::Test
)
set_target_properties(titlebar_headphone_mute_test PROPERTIES AUTOMOC ON)
add_test(NAME titlebar_headphone_mute_test COMMAND titlebar_headphone_mute_test)
set_tests_properties(titlebar_headphone_mute_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Which radio-mixer controls exist on the connected radio:
# MixerControlAvailability.h's truth table plus the title bar's headphone dim.
# Same TitleBar link set as titlebar_headphone_mute_test above — TitleBar's
# constructor builds the brand mark, the radio strip and the caption controls,
# so every target that links it needs those three too.
add_executable(mixer_control_availability_test
    tests/mixer_control_availability_test.cpp
    src/gui/TitleBar.cpp
    $<TARGET_OBJECTS:aether_test_network_diagnostics>
    src/gui/RoundedMenu.cpp
    src/gui/BrandMark.cpp
    $<TARGET_OBJECTS:aether_test_radio_tab_bar>
    src/gui/WindowCaptionButtons.cpp
    src/gui/FramelessMessageBox.cpp
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(mixer_control_availability_test PRIVATE src tests)
target_link_libraries(mixer_control_availability_test PRIVATE
    Qt6::Core Qt6::Widgets Qt6::Network Qt6::Test
)
set_target_properties(mixer_control_availability_test PROPERTIES AUTOMOC ON)
add_test(NAME mixer_control_availability_test COMMAND mixer_control_availability_test)
set_tests_properties(mixer_control_availability_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(unified_title_bar_test
    tests/unified_title_bar_test.cpp
    src/gui/TitleBar.cpp
    $<TARGET_OBJECTS:aether_test_network_diagnostics>
    src/gui/RoundedMenu.cpp
    src/gui/BrandMark.cpp
    $<TARGET_OBJECTS:aether_test_radio_tab_bar>
    src/gui/WindowCaptionButtons.cpp
    src/gui/FramelessMessageBox.cpp
    $<TARGET_OBJECTS:aether_test_persistent_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(unified_title_bar_test PRIVATE src)
target_link_libraries(unified_title_bar_test PRIVATE
    aether_sqlite3
    Qt6::Core Qt6::Widgets Qt6::Network Qt6::Test
)
set_target_properties(unified_title_bar_test PROPERTIES AUTOMOC ON)
add_test(NAME unified_title_bar_test COMMAND unified_title_bar_test)
set_tests_properties(unified_title_bar_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

if(APPLE)
    add_executable(mac_native_window_title_test
        tests/mac_native_window_title_test.mm
        src/gui/mac/NativeWindowTitle.mm)
    target_include_directories(mac_native_window_title_test PRIVATE src)
    target_link_libraries(mac_native_window_title_test PRIVATE Qt6::Widgets "-framework AppKit")
    add_test(NAME mac_native_window_title_test COMMAND mac_native_window_title_test)
    # A hidden Cocoa window checks native ownership; offscreen cannot reach AppKit.
    set_tests_properties(mac_native_window_title_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)

    add_executable(mac_pan_accessibility_test
        tests/mac_pan_accessibility_test.mm
        $<TARGET_OBJECTS:aether_test_drag_value_popup>)
    target_include_directories(mac_pan_accessibility_test PRIVATE src)
    target_link_libraries(mac_pan_accessibility_test PRIVATE
        aethercore Qt6::Widgets "-framework AppKit")
    add_test(NAME mac_pan_accessibility_test COMMAND mac_pan_accessibility_test)
    set_tests_properties(mac_pan_accessibility_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)

    foreach(titlebar_target IN ITEMS unified_title_bar_test titlebar_headphone_mute_test hl2_pc_audio_lock_test
            mixer_control_availability_test)
        target_sources(${titlebar_target} PRIVATE src/gui/mac/NativeWindowTitle.mm)
        target_link_libraries(${titlebar_target} PRIVATE "-framework AppKit")
    endforeach()
endif()

# RS-BA1 retransmit buffer eviction across the 0xFFFF sequence wrap.
add_executable(icom_replay_test tests/icom_replay_test.cpp)
target_include_directories(icom_replay_test PRIVATE src)
target_link_libraries(icom_replay_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME icom_replay_test COMMAND icom_replay_test)

# Pure index arithmetic lifted out of RxApplet — no GUI, no radio.
add_executable(rx_filter_step_test tests/rx_filter_step_test.cpp)
target_include_directories(rx_filter_step_test PRIVATE src)
target_link_libraries(rx_filter_step_test PRIVATE Qt6::Core)
add_test(NAME rx_filter_step_test COMMAND rx_filter_step_test)

# Socket-free passband interaction math. Pins mode-aware skirt scaling and the
# untouched-edge anchor contract without constructing the full desktop applet.
add_executable(filter_passband_math_test tests/filter_passband_math_test.cpp)
target_include_directories(filter_passband_math_test PRIVATE src)
target_link_libraries(filter_passband_math_test PRIVATE Qt6::Core)
add_test(NAME filter_passband_math_test COMMAND filter_passband_math_test)

# Socket-free Qt event injection: empty capabilities preserve legacy gestures,
# while advertised limits still reach the production widget (PR #5363).
add_executable(filter_passband_widget_test
    tests/filter_passband_widget_test.cpp
    src/gui/FilterPassbandWidget.cpp
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(filter_passband_widget_test PRIVATE src)
target_link_libraries(filter_passband_widget_test PRIVATE Qt6::Widgets)
add_test(NAME filter_passband_widget_test COMMAND filter_passband_widget_test)
set_tests_properties(filter_passband_widget_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(amp_applet_test
    tests/amp_applet_test.cpp
    $<TARGET_OBJECTS:aether_test_resources>
    src/gui/AmpApplet.cpp
    src/gui/containers/ContainerTitleBar.cpp
    src/gui/AccessoryPanelWidgets.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    src/models/AmpModel.cpp
    src/core/PgxlConnection.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(amp_applet_test PRIVATE src)
target_link_libraries(amp_applet_test PRIVATE
    Qt6::Core Qt6::Widgets Qt6::Network Qt6::Test
)
set_target_properties(amp_applet_test PROPERTIES AUTOMOC ON)
add_test(NAME amp_applet_test COMMAND amp_applet_test)
set_tests_properties(amp_applet_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Socket-free legacy display-key retirement, including WNB and per-pan isolation.
add_executable(radio_owned_display_settings_test tests/radio_owned_display_settings_test.cpp)
target_include_directories(radio_owned_display_settings_test PRIVATE src tests)
target_link_libraries(radio_owned_display_settings_test PRIVATE aethercore Qt6::Core)
add_test(NAME radio_owned_display_settings_test COMMAND radio_owned_display_settings_test)

# Socket-free validation of scoped client display documents.
add_executable(client_display_settings_test tests/client_display_settings_test.cpp)
target_include_directories(client_display_settings_test PRIVATE src tests)
target_link_libraries(client_display_settings_test PRIVATE aethercore Qt6::Core)
add_test(NAME client_display_settings_test COMMAND client_display_settings_test)

# FFT FPS and the dBm range in the same ClientDisplay document.
# Socket-free: the real settings store in a TestSettingsProfile, and four
# backends constructed only to read capabilities() (Qt6::Network for their
# headers, as noise_floor_auto_adjust_gate_test). AETHER_SOURCE_DIR because the
# last block reads the MainWindow wiring and SpectrumWidget as text: neither
# links into a test.
add_executable(client_display_pan_settings_test
    tests/client_display_pan_settings_test.cpp)
target_include_directories(client_display_pan_settings_test PRIVATE src tests)
target_link_libraries(client_display_pan_settings_test PRIVATE
    aethercore Qt6::Core Qt6::Network)
target_compile_definitions(client_display_pan_settings_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME client_display_pan_settings_test
         COMMAND client_display_pan_settings_test)

# Typed pan lifecycle and display controls through the production Flex encoder
# and RadioModel fences. Socket-free: the backend records requests and its
# RadioConnection is never opened.
add_executable(pan_control_routing_test tests/pan_control_routing_test.cpp)
target_include_directories(pan_control_routing_test PRIVATE src tests)
target_link_libraries(pan_control_routing_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME pan_control_routing_test COMMAND pan_control_routing_test)
set_tests_properties(pan_control_routing_test PROPERTIES TIMEOUT 30)

# Socket-free audio/IQ allocation and EQ control through production encoders.
add_executable(audio_control_routing_test tests/audio_control_routing_test.cpp)
target_include_directories(audio_control_routing_test PRIVATE src tests)
target_link_libraries(audio_control_routing_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME audio_control_routing_test COMMAND audio_control_routing_test)
set_tests_properties(audio_control_routing_test PROPERTIES TIMEOUT 30)

# A DAX IQ lease that loses its channel to another owner stops forwarding and binding.
add_executable(dax_iq_channel_lease_test tests/dax_iq_channel_lease_test.cpp)
target_include_directories(dax_iq_channel_lease_test PRIVATE src tests)
target_link_libraries(dax_iq_channel_lease_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME dax_iq_channel_lease_test COMMAND dax_iq_channel_lease_test)
set_tests_properties(dax_iq_channel_lease_test PROPERTIES TIMEOUT 30)

# C-QUAM mutes the radio only while its stereo can be heard, and is silent on transmit.
add_executable(cquam_model_test tests/cquam_model_test.cpp)
target_include_directories(cquam_model_test PRIVATE src tests)
target_link_libraries(cquam_model_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME cquam_model_test COMMAND cquam_model_test)
set_tests_properties(cquam_model_test PROPERTIES TIMEOUT 60)

# Station exposure accounting is specific to the offline bench.
add_executable(pd_bench_exposure_test tests/pd_bench_exposure_test.cpp
    tools/aetherpd-offline/BenchExposure.cpp)
target_include_directories(pd_bench_exposure_test PRIVATE tools/aetherpd-offline)
target_link_libraries(pd_bench_exposure_test PRIVATE Qt6::Core)
add_test(NAME pd_bench_exposure_test COMMAND pd_bench_exposure_test)
set_tests_properties(pd_bench_exposure_test PROPERTIES TIMEOUT 30)

# The candidate acquisition worker needs unnamed POSIX semaphores and PI mutexes.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(desktop_pd_test tools/aetherpd-offline/bench.cpp)
    set_target_properties(desktop_pd_test PROPERTIES OUTPUT_NAME aetherpd_bench)
    target_include_directories(desktop_pd_test PRIVATE src tools/aetherpd-offline)
    target_link_libraries(desktop_pd_test PRIVATE aethercore Qt6::Network)
    add_test(NAME desktop_pd_test COMMAND desktop_pd_test)
    set_tests_properties(desktop_pd_test PROPERTIES TIMEOUT 90)
    # Talks to a real radio. Not a test, and built by name only.
    add_executable(aetherpd_station EXCLUDE_FROM_ALL tools/aetherpd-offline/station.cpp
        tools/aetherpd-offline/BenchExposure.cpp)
    target_include_directories(aetherpd_station PRIVATE src tools/aetherpd-offline)
    target_link_libraries(aetherpd_station PRIVATE aethercore Qt6::Network)
    # The app's models against a real radio, receive only. By name only.
    add_executable(aetherpd_product EXCLUDE_FROM_ALL tools/aetherpd-offline/product.cpp)
    target_include_directories(aetherpd_product PRIVATE src)
    target_link_libraries(aetherpd_product PRIVATE aethercore Qt6::Network)
endif()

# TX linearity measurement core. Hardware-free: every expected value comes in
# closed form from the amplifier model in tests/TxLinearityTestSignals.h.
add_executable(tx_linearity_spectrum_test tests/tx_linearity_spectrum_test.cpp)
target_include_directories(tx_linearity_spectrum_test PRIVATE src tests)
target_link_libraries(tx_linearity_spectrum_test PRIVATE aethercore Qt6::Core)
add_test(NAME tx_linearity_spectrum_test COMMAND tx_linearity_spectrum_test)
set_tests_properties(tx_linearity_spectrum_test PROPERTIES TIMEOUT 60)
add_executable(tx_linearity_imd_test tests/tx_linearity_imd_test.cpp)
target_include_directories(tx_linearity_imd_test PRIVATE src tests)
target_link_libraries(tx_linearity_imd_test PRIVATE aethercore Qt6::Core)
add_test(NAME tx_linearity_imd_test COMMAND tx_linearity_imd_test)
set_tests_properties(tx_linearity_imd_test PROPERTIES TIMEOUT 60)
add_executable(tx_linearity_safety_test tests/tx_linearity_safety_test.cpp)
target_include_directories(tx_linearity_safety_test PRIVATE src tests)
target_link_libraries(tx_linearity_safety_test PRIVATE aethercore Qt6::Core)
add_test(NAME tx_linearity_safety_test COMMAND tx_linearity_safety_test)
set_tests_properties(tx_linearity_safety_test PROPERTIES TIMEOUT 60)
add_executable(tx_linearity_settings_test tests/tx_linearity_settings_test.cpp)
target_include_directories(tx_linearity_settings_test PRIVATE src tests)
target_link_libraries(tx_linearity_settings_test PRIVATE aethercore Qt6::Core)
add_test(NAME tx_linearity_settings_test COMMAND tx_linearity_settings_test)
set_tests_properties(tx_linearity_settings_test PROPERTIES TIMEOUT 60)

add_executable(tx_linearity_live_test tests/tx_linearity_live_test.cpp)
target_include_directories(tx_linearity_live_test PRIVATE src tests)
target_link_libraries(tx_linearity_live_test PRIVATE aethercore Qt6::Core)
add_test(NAME tx_linearity_live_test COMMAND tx_linearity_live_test)
set_tests_properties(tx_linearity_live_test PROPERTIES TIMEOUT 120)

# Diversity steering against made-up antennas with a known answer (#6589).
add_executable(diversity_steering_test tests/diversity_steering_test.cpp)
target_include_directories(diversity_steering_test PRIVATE src tests)
target_link_libraries(diversity_steering_test PRIVATE aethercore Qt6::Core)
add_test(NAME diversity_steering_test COMMAND diversity_steering_test)

# When Auto ESC measures, steers and waits, against a made-up radio (#8354).
add_executable(esc_autopilot_test tests/esc_autopilot_test.cpp)
target_include_directories(esc_autopilot_test PRIVATE src tests)
target_link_libraries(esc_autopilot_test PRIVATE aethercore Qt6::Core)
add_test(NAME esc_autopilot_test COMMAND esc_autopilot_test)

# Auto ESC on a radio: what it borrows, sets, leaves alone and gives back (#8354).
add_executable(diversity_model_test tests/diversity_model_test.cpp)
target_include_directories(diversity_model_test PRIVATE src tests)
target_link_libraries(diversity_model_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME diversity_model_test COMMAND diversity_model_test)

# The two antennas' IQ side by side, by the radio's time stamps (#8354).
add_executable(diversity_iq_pair_test tests/diversity_iq_pair_test.cpp)
target_link_libraries(diversity_iq_pair_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME diversity_iq_pair_test COMMAND diversity_iq_pair_test)

# The second antenna's IQ source stays out of the model (#8354).
add_executable(flex_antenna_iq_source_test tests/flex_antenna_iq_source_test.cpp)
target_include_directories(flex_antenna_iq_source_test PRIVATE src tests)
target_link_libraries(flex_antenna_iq_source_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME flex_antenna_iq_source_test COMMAND flex_antenna_iq_source_test)
set_tests_properties(diversity_steering_test PROPERTIES TIMEOUT 60)

# What the sampler's IQ sounds like, by mode.
add_executable(on_air_recorder_test tests/on_air_recorder_test.cpp)
target_include_directories(on_air_recorder_test PRIVATE src)
target_link_libraries(on_air_recorder_test PRIVATE aethercore)
add_test(NAME on_air_recorder_test COMMAND on_air_recorder_test)
set_tests_properties(on_air_recorder_test PROPERTIES TIMEOUT 60)

# REC and PLAY around a transmission: it waits for the operator, never keys, and
# plays nothing while they transmit.
add_executable(on_air_monitor_test tests/on_air_monitor_test.cpp)
target_include_directories(on_air_monitor_test PRIVATE src tests)
target_link_libraries(on_air_monitor_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME on_air_monitor_test COMMAND on_air_monitor_test)
set_tests_properties(on_air_monitor_test PROPERTIES TIMEOUT 60)

# The linearity check through RadioModel, the DAX IQ path and TxController:
# feedback to figures, the interlocks, and that live mode never keys.
add_executable(tx_linearity_model_test tests/tx_linearity_model_test.cpp)
target_include_directories(tx_linearity_model_test PRIVATE src tests)
target_link_libraries(tx_linearity_model_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME tx_linearity_model_test COMMAND tx_linearity_model_test)
set_tests_properties(tx_linearity_model_test PROPERTIES TIMEOUT 120)

add_executable(tx_linearity_panel_test
    tests/tx_linearity_panel_test.cpp
    src/gui/LightCombo.cpp
    src/gui/StageLight.cpp
    src/gui/StageView.cpp
    src/gui/TxLinearityLiveView.cpp
    src/gui/TxLinearityPanel.cpp
    src/gui/TxLinearityReport.cpp
    src/gui/TxLinearityReportView.cpp
    src/gui/TxLinearitySpectrumView.cpp
    src/gui/TxPowerBar.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(tx_linearity_panel_test PRIVATE src tests)
target_link_libraries(tx_linearity_panel_test PRIVATE aethercore Qt6::Widgets Qt6::Network Qt6::Test)
add_test(NAME tx_linearity_panel_test COMMAND tx_linearity_panel_test)
set_tests_properties(tx_linearity_panel_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)

# What the Linearity pictures draw, and that Stop outranks everything while a
# test transmits.
add_executable(tx_linearity_picture_test
    tests/tx_linearity_picture_test.cpp
    src/gui/LightCombo.cpp
    src/gui/StageLight.cpp
    src/gui/StageView.cpp
    src/gui/TxLinearityLiveView.cpp
    src/gui/TxLinearityPanel.cpp
    src/gui/TxLinearityReport.cpp
    src/gui/TxLinearityReportView.cpp
    src/gui/TxLinearitySpectrumView.cpp
    src/gui/TxPowerBar.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(tx_linearity_picture_test PRIVATE src tests)
target_link_libraries(tx_linearity_picture_test PRIVATE aethercore Qt6::Widgets Qt6::Network Qt6::Test)
add_test(NAME tx_linearity_picture_test COMMAND tx_linearity_picture_test)
set_tests_properties(tx_linearity_picture_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)

# Socket-free Flex status parsing through RadioModel's real routing seam.
add_executable(radiomodel_spot_status_test tests/radiomodel_spot_status_test.cpp)
target_include_directories(radiomodel_spot_status_test PRIVATE src tests)
target_link_libraries(radiomodel_spot_status_test PRIVATE aethercore Qt6::Core)
add_test(NAME radiomodel_spot_status_test COMMAND radiomodel_spot_status_test)
add_executable(spot_duplicates_test
    tests/spot_duplicates_test.cpp
    src/models/SpotModel.cpp
)
target_include_directories(spot_duplicates_test PRIVATE src)
target_link_libraries(spot_duplicates_test PRIVATE Qt6::Core)
add_test(NAME spot_duplicates_test COMMAND spot_duplicates_test)

# RadioModel's own client-owned state on an ANAN: the master-volume read-back,
# the restored line-out level, and the Tuning-domain step. Socket-free, through
# setBackendForTest() and a TestSettingsProfile store.
add_executable(radio_model_client_state_test tests/radio_model_client_state_test.cpp)
target_include_directories(radio_model_client_state_test PRIVATE src tests)
target_link_libraries(radio_model_client_state_test PRIVATE
    aethercore Qt6::Core Qt6::Network)
add_test(NAME radio_model_client_state_test COMMAND radio_model_client_state_test)
set_tests_properties(radio_model_client_state_test PROPERTIES TIMEOUT 120)

# The Display panel's FFT FPS slider runs the bounds ClientDisplaySettings
# stores. Same link set and shape as spectrum_overlay_dax_availability_test.
add_executable(spectrum_overlay_fft_fps_bounds_test
    tests/spectrum_overlay_fft_fps_bounds_test.cpp
    $<TARGET_OBJECTS:aether_test_spectrum_overlay_menu>
    src/gui/FrontEndOverloadIndicator.cpp
    $<TARGET_OBJECTS:aether_test_spectrum_overlay_wheel_guard>
    $<TARGET_OBJECTS:aether_test_memory_browse_panel>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_dsp_param_popup>
)
target_include_directories(spectrum_overlay_fft_fps_bounds_test PRIVATE src tests)
if(DEBIAN_GPU_FIX_REQUIRED)
    target_include_directories(spectrum_overlay_fft_fps_bounds_test PRIVATE
        "${DEBIAN_PRIVATE_INC}"
        "${DEBIAN_PRIVATE_INC}/QtGui"
    )
endif()
if(QT_FRAMEWORK_PRIVATE_INC)
    target_include_directories(spectrum_overlay_fft_fps_bounds_test PRIVATE
        "${QT_FRAMEWORK_PRIVATE_INC}"
        "${QT_FRAMEWORK_PRIVATE_INC}/QtGui"
    )
endif()
target_link_libraries(spectrum_overlay_fft_fps_bounds_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test
)
if(TARGET Qt6::GuiPrivate)
    target_link_libraries(spectrum_overlay_fft_fps_bounds_test PRIVATE Qt6::GuiPrivate)
endif()
set_target_properties(spectrum_overlay_fft_fps_bounds_test PROPERTIES AUTOMOC ON)
add_test(NAME spectrum_overlay_fft_fps_bounds_test
         COMMAND spectrum_overlay_fft_fps_bounds_test)
set_tests_properties(spectrum_overlay_fft_fps_bounds_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The Display panel's Scrollback row: layout, apply on release, dimmed state.
# Same link set as spectrum_overlay_fft_fps_bounds_test.
add_executable(spectrum_overlay_scrollback_test
    tests/spectrum_overlay_scrollback_test.cpp
    $<TARGET_OBJECTS:aether_test_spectrum_overlay_menu>
    src/gui/FrontEndOverloadIndicator.cpp
    $<TARGET_OBJECTS:aether_test_spectrum_overlay_wheel_guard>
    $<TARGET_OBJECTS:aether_test_memory_browse_panel>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_dsp_param_popup>
)
target_include_directories(spectrum_overlay_scrollback_test PRIVATE src tests)
if(DEBIAN_GPU_FIX_REQUIRED)
    target_include_directories(spectrum_overlay_scrollback_test PRIVATE
        "${DEBIAN_PRIVATE_INC}"
        "${DEBIAN_PRIVATE_INC}/QtGui"
    )
endif()
if(QT_FRAMEWORK_PRIVATE_INC)
    target_include_directories(spectrum_overlay_scrollback_test PRIVATE
        "${QT_FRAMEWORK_PRIVATE_INC}"
        "${QT_FRAMEWORK_PRIVATE_INC}/QtGui"
    )
endif()
target_link_libraries(spectrum_overlay_scrollback_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test
)
if(TARGET Qt6::GuiPrivate)
    target_link_libraries(spectrum_overlay_scrollback_test PRIVATE Qt6::GuiPrivate)
endif()
set_target_properties(spectrum_overlay_scrollback_test PROPERTIES AUTOMOC ON)
add_test(NAME spectrum_overlay_scrollback_test
         COMMAND spectrum_overlay_scrollback_test)
set_tests_properties(spectrum_overlay_scrollback_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Memory drawer containment and scrolling through the actual overlay menu.
# Widget-only regression coverage, no backend or sockets.
add_executable(spectrum_overlay_memory_layout_test
    tests/spectrum_overlay_memory_layout_test.cpp
    $<TARGET_OBJECTS:aether_test_spectrum_overlay_menu>
    src/gui/FrontEndOverloadIndicator.cpp
    $<TARGET_OBJECTS:aether_test_spectrum_overlay_wheel_guard>
    $<TARGET_OBJECTS:aether_test_memory_browse_panel>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_dsp_param_popup>
)
target_include_directories(spectrum_overlay_memory_layout_test PRIVATE src tests)
if(DEBIAN_GPU_FIX_REQUIRED)
    target_include_directories(spectrum_overlay_memory_layout_test PRIVATE
        "${DEBIAN_PRIVATE_INC}"
        "${DEBIAN_PRIVATE_INC}/QtGui"
    )
endif()
if(QT_FRAMEWORK_PRIVATE_INC)
    target_include_directories(spectrum_overlay_memory_layout_test PRIVATE
        "${QT_FRAMEWORK_PRIVATE_INC}"
        "${QT_FRAMEWORK_PRIVATE_INC}/QtGui"
    )
endif()
target_link_libraries(spectrum_overlay_memory_layout_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test
)
if(TARGET Qt6::GuiPrivate)
    target_link_libraries(spectrum_overlay_memory_layout_test PRIVATE Qt6::GuiPrivate)
endif()
set_target_properties(spectrum_overlay_memory_layout_test PROPERTIES AUTOMOC ON)
add_test(NAME spectrum_overlay_memory_layout_test
         COMMAND spectrum_overlay_memory_layout_test)
set_tests_properties(spectrum_overlay_memory_layout_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Socket-free injection into real SliceModel/RxApplet/VfoWidget objects.
# RadioModel supplies identity only; no connectRadio call or firmware peer.
add_executable(rx_applet_squelch_reconciliation_test
    tests/rx_applet_squelch_reconciliation_test.cpp
    $<TARGET_OBJECTS:aether_test_rx_applet>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_vfo_widget>
    $<TARGET_OBJECTS:aether_test_dsp_advanced_controls>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_mode_filter_presets>
    $<TARGET_OBJECTS:aether_test_vfo_display_defaults>
    src/gui/FrequencyEntryParser.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_filter_passband_widget>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_slice_label>
    $<TARGET_OBJECTS:aether_test_phase_knob>
    $<TARGET_OBJECTS:aether_test_tuning_indicator_bar>
    $<TARGET_OBJECTS:aether_test_smart_mtr_widget>
    src/gui/SmartMtrConfig.cpp
    $<TARGET_OBJECTS:aether_test_meter_view_controller>
    $<TARGET_OBJECTS:aether_test_adaptive_filter_controls>
)
target_include_directories(rx_applet_squelch_reconciliation_test PRIVATE src)
target_link_libraries(rx_applet_squelch_reconciliation_test PRIVATE
    aethercore Qt6::Widgets Qt6::Test
)
add_test(NAME rx_applet_squelch_reconciliation_test
         COMMAND rx_applet_squelch_reconciliation_test)
set_tests_properties(rx_applet_squelch_reconciliation_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# #6506: real RX applet and automation reflection, injected session only.
add_executable(auto_agc_threshold_gui_test
    tests/auto_agc_threshold_gui_test.cpp
    $<TARGET_OBJECTS:aether_test_resources>
    src/gui/AgcCalibrationDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_rx_applet>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_vfo_widget>
    $<TARGET_OBJECTS:aether_test_dsp_advanced_controls>
    $<TARGET_OBJECTS:aether_test_mode_filter_presets>
    $<TARGET_OBJECTS:aether_test_vfo_display_defaults>
    src/gui/FrequencyEntryParser.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_filter_passband_widget>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_slice_label>
    $<TARGET_OBJECTS:aether_test_phase_knob>
    $<TARGET_OBJECTS:aether_test_tuning_indicator_bar>
    $<TARGET_OBJECTS:aether_test_smart_mtr_widget>
    src/gui/SmartMtrConfig.cpp
    $<TARGET_OBJECTS:aether_test_meter_view_controller>
    $<TARGET_OBJECTS:aether_test_adaptive_filter_controls>
)
target_include_directories(auto_agc_threshold_gui_test PRIVATE src tests)
target_link_libraries(auto_agc_threshold_gui_test PRIVATE
    aetherdesktop_support Qt6::Widgets Qt6::Test
)
target_compile_definitions(auto_agc_threshold_gui_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME auto_agc_threshold_gui_test
         COMMAND auto_agc_threshold_gui_test)
set_tests_properties(auto_agc_threshold_gui_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Socket-free real VFO/SmartMTR paint and label invalidation regression.
add_executable(vfo_meter_overlay_invalidation_test
    tests/vfo_meter_overlay_invalidation_test.cpp
    $<TARGET_OBJECTS:aether_test_rx_applet>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_vfo_widget>
    $<TARGET_OBJECTS:aether_test_dsp_advanced_controls>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_mode_filter_presets>
    $<TARGET_OBJECTS:aether_test_vfo_display_defaults>
    src/gui/FrequencyEntryParser.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_filter_passband_widget>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_slice_label>
    $<TARGET_OBJECTS:aether_test_phase_knob>
    $<TARGET_OBJECTS:aether_test_tuning_indicator_bar>
    $<TARGET_OBJECTS:aether_test_smart_mtr_widget>
    src/gui/SmartMtrConfig.cpp
    $<TARGET_OBJECTS:aether_test_meter_view_controller>
    $<TARGET_OBJECTS:aether_test_adaptive_filter_controls>
)
target_include_directories(vfo_meter_overlay_invalidation_test PRIVATE src)
target_link_libraries(vfo_meter_overlay_invalidation_test PRIVATE
    aethercore Qt6::Widgets Qt6::Test
)
add_test(NAME vfo_meter_overlay_invalidation_test
         COMMAND vfo_meter_overlay_invalidation_test)
set_tests_properties(vfo_meter_overlay_invalidation_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(vfo_frequency_size_test
    tests/vfo_frequency_size_test.cpp
    $<TARGET_OBJECTS:aether_test_rx_applet>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_vfo_widget>
    $<TARGET_OBJECTS:aether_test_dsp_advanced_controls>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_mode_filter_presets>
    $<TARGET_OBJECTS:aether_test_vfo_display_defaults>
    src/gui/FrequencyEntryParser.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_filter_passband_widget>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_slice_label>
    $<TARGET_OBJECTS:aether_test_phase_knob>
    $<TARGET_OBJECTS:aether_test_tuning_indicator_bar>
    $<TARGET_OBJECTS:aether_test_smart_mtr_widget>
    src/gui/SmartMtrConfig.cpp
    $<TARGET_OBJECTS:aether_test_meter_view_controller>
    $<TARGET_OBJECTS:aether_test_adaptive_filter_controls>
)
target_include_directories(vfo_frequency_size_test PRIVATE src tests)
target_compile_definitions(vfo_frequency_size_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(vfo_frequency_size_test PRIVATE
    aethercore Qt6::Widgets Qt6::Test
)
add_test(NAME vfo_frequency_size_test
         COMMAND vfo_frequency_size_test)
set_tests_properties(vfo_frequency_size_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Socket-free: the glass VFO flag of AetherSDR 2027 (#8251).
add_executable(vfo_flag_glass_test
    tests/vfo_flag_glass_test.cpp
    $<TARGET_OBJECTS:aether_test_resources>
    $<TARGET_OBJECTS:aether_test_rx_applet>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_vfo_widget>
    $<TARGET_OBJECTS:aether_test_dsp_advanced_controls>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_mode_filter_presets>
    $<TARGET_OBJECTS:aether_test_vfo_display_defaults>
    src/gui/FrequencyEntryParser.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_filter_passband_widget>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_slice_label>
    $<TARGET_OBJECTS:aether_test_phase_knob>
    $<TARGET_OBJECTS:aether_test_tuning_indicator_bar>
    $<TARGET_OBJECTS:aether_test_smart_mtr_widget>
    src/gui/SmartMtrConfig.cpp
    $<TARGET_OBJECTS:aether_test_meter_view_controller>
    $<TARGET_OBJECTS:aether_test_adaptive_filter_controls>
)
target_include_directories(vfo_flag_glass_test PRIVATE src tests)
target_link_libraries(vfo_flag_glass_test PRIVATE
    aethercore Qt6::Widgets Qt6::Test
)
add_test(NAME vfo_flag_glass_test
         COMMAND vfo_flag_glass_test)
set_tests_properties(vfo_flag_glass_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Socket-free: the VFO DAX list names a reserved slot's channel (#7139).
add_executable(vfo_dax_reserved_test
    tests/vfo_dax_reserved_test.cpp
    $<TARGET_OBJECTS:aether_test_rx_applet>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_vfo_widget>
    $<TARGET_OBJECTS:aether_test_dsp_advanced_controls>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_mode_filter_presets>
    $<TARGET_OBJECTS:aether_test_vfo_display_defaults>
    src/gui/FrequencyEntryParser.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_filter_passband_widget>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_slice_label>
    $<TARGET_OBJECTS:aether_test_phase_knob>
    $<TARGET_OBJECTS:aether_test_tuning_indicator_bar>
    $<TARGET_OBJECTS:aether_test_smart_mtr_widget>
    src/gui/SmartMtrConfig.cpp
    $<TARGET_OBJECTS:aether_test_meter_view_controller>
    $<TARGET_OBJECTS:aether_test_adaptive_filter_controls>
)
target_include_directories(vfo_dax_reserved_test PRIVATE src)
target_link_libraries(vfo_dax_reserved_test PRIVATE
    aethercore Qt6::Widgets Qt6::Test
)
add_test(NAME vfo_dax_reserved_test
         COMMAND vfo_dax_reserved_test)
set_tests_properties(vfo_dax_reserved_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# FM filter capability and edge routing through the real RX and VFO widgets.
# Injects capability data; no socket, USB access or synthetic firmware peer.
add_executable(fm_filter_controls_test
    tests/fm_filter_controls_test.cpp
    $<TARGET_OBJECTS:aether_test_rx_applet>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_vfo_widget>
    $<TARGET_OBJECTS:aether_test_dsp_advanced_controls>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_mode_filter_presets>
    $<TARGET_OBJECTS:aether_test_vfo_display_defaults>
    src/gui/FrequencyEntryParser.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_filter_passband_widget>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_slice_label>
    $<TARGET_OBJECTS:aether_test_phase_knob>
    $<TARGET_OBJECTS:aether_test_tuning_indicator_bar>
    $<TARGET_OBJECTS:aether_test_smart_mtr_widget>
    src/gui/SmartMtrConfig.cpp
    $<TARGET_OBJECTS:aether_test_meter_view_controller>
    $<TARGET_OBJECTS:aether_test_adaptive_filter_controls>
)
target_compile_definitions(fm_filter_controls_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(fm_filter_controls_test PRIVATE src)
target_link_libraries(fm_filter_controls_test PRIVATE
    aethercore Qt6::Widgets Qt6::Test
)
add_test(NAME fm_filter_controls_test
         COMMAND fm_filter_controls_test)
set_tests_properties(fm_filter_controls_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(rx_filter_preset_cycle_test
    tests/rx_filter_preset_cycle_test.cpp
    $<TARGET_OBJECTS:aether_test_rx_applet>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_vfo_widget>
    $<TARGET_OBJECTS:aether_test_dsp_advanced_controls>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_mode_filter_presets>
    $<TARGET_OBJECTS:aether_test_vfo_display_defaults>
    src/gui/FrequencyEntryParser.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_filter_passband_widget>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_slice_label>
    $<TARGET_OBJECTS:aether_test_phase_knob>
    $<TARGET_OBJECTS:aether_test_tuning_indicator_bar>
    $<TARGET_OBJECTS:aether_test_smart_mtr_widget>
    src/gui/SmartMtrConfig.cpp
    $<TARGET_OBJECTS:aether_test_meter_view_controller>
    $<TARGET_OBJECTS:aether_test_adaptive_filter_controls>
)
target_include_directories(rx_filter_preset_cycle_test PRIVATE src)
target_link_libraries(rx_filter_preset_cycle_test PRIVATE
    aethercore Qt6::Widgets Qt6::Test
)
add_test(NAME rx_filter_preset_cycle_test
         COMMAND rx_filter_preset_cycle_test)
set_tests_properties(rx_filter_preset_cycle_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(wfm_controls_test
    tests/wfm_controls_test.cpp
    src/gui/WfmApplet.cpp
    src/gui/WfmLockScope.cpp
    $<TARGET_OBJECTS:aether_test_rx_applet>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_vfo_widget>
    $<TARGET_OBJECTS:aether_test_dsp_advanced_controls>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_mode_filter_presets>
    $<TARGET_OBJECTS:aether_test_vfo_display_defaults>
    src/gui/FrequencyEntryParser.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_filter_passband_widget>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_slice_label>
    $<TARGET_OBJECTS:aether_test_phase_knob>
    $<TARGET_OBJECTS:aether_test_tuning_indicator_bar>
    $<TARGET_OBJECTS:aether_test_smart_mtr_widget>
    src/gui/SmartMtrConfig.cpp
    $<TARGET_OBJECTS:aether_test_meter_view_controller>
    $<TARGET_OBJECTS:aether_test_adaptive_filter_controls>
)
target_include_directories(wfm_controls_test PRIVATE src)
target_link_libraries(wfm_controls_test PRIVATE
    aethercore Qt6::Widgets Qt6::Test
)
add_test(NAME wfm_controls_test
         COMMAND wfm_controls_test)
set_tests_properties(wfm_controls_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The VFO flag's AetherRX / AetherTX launchers stay the same width on every
# mode's DSP grid. Same socket-free build as the squelch test above.
add_executable(vfo_dsp_launcher_width_test
    tests/vfo_dsp_launcher_width_test.cpp
    $<TARGET_OBJECTS:aether_test_rx_applet>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_vfo_widget>
    $<TARGET_OBJECTS:aether_test_dsp_advanced_controls>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_mode_filter_presets>
    $<TARGET_OBJECTS:aether_test_vfo_display_defaults>
    src/gui/FrequencyEntryParser.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_filter_passband_widget>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_slice_label>
    $<TARGET_OBJECTS:aether_test_phase_knob>
    $<TARGET_OBJECTS:aether_test_tuning_indicator_bar>
    $<TARGET_OBJECTS:aether_test_smart_mtr_widget>
    src/gui/SmartMtrConfig.cpp
    $<TARGET_OBJECTS:aether_test_meter_view_controller>
    $<TARGET_OBJECTS:aether_test_adaptive_filter_controls>
)
target_include_directories(vfo_dsp_launcher_width_test PRIVATE src)
target_link_libraries(vfo_dsp_launcher_width_test PRIVATE
    aethercore Qt6::Widgets Qt6::Test
)
add_test(NAME vfo_dsp_launcher_width_test
         COMMAND vfo_dsp_launcher_width_test)
set_tests_properties(vfo_dsp_launcher_width_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The VFO DSP tab's RTTY Mark/Shift ◀ ▶ and label scroll stay inside the app's
# range (#7093). Same socket-free build as the launcher-width test above.
add_executable(vfo_rtty_step_limits_test
    tests/vfo_rtty_step_limits_test.cpp
    $<TARGET_OBJECTS:aether_test_rx_applet>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_vfo_widget>
    $<TARGET_OBJECTS:aether_test_dsp_advanced_controls>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_mode_filter_presets>
    $<TARGET_OBJECTS:aether_test_vfo_display_defaults>
    src/gui/FrequencyEntryParser.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_filter_passband_widget>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_slice_label>
    $<TARGET_OBJECTS:aether_test_phase_knob>
    $<TARGET_OBJECTS:aether_test_tuning_indicator_bar>
    $<TARGET_OBJECTS:aether_test_smart_mtr_widget>
    src/gui/SmartMtrConfig.cpp
    $<TARGET_OBJECTS:aether_test_meter_view_controller>
    $<TARGET_OBJECTS:aether_test_adaptive_filter_controls>
)
target_include_directories(vfo_rtty_step_limits_test PRIVATE src)
target_link_libraries(vfo_rtty_step_limits_test PRIVATE
    aethercore Qt6::Widgets Qt6::Test
)
add_test(NAME vfo_rtty_step_limits_test
         COMMAND vfo_rtty_step_limits_test)
set_tests_properties(vfo_rtty_step_limits_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Socket-free NRS requests/readback through the production bridge dispatcher,
# model, Flex encoder and VFO. Firmware/status/transport are injected; no listener.
add_executable(nrs_level_range_test
    tests/nrs_level_range_test.cpp
    $<TARGET_OBJECTS:aether_test_resources>
    $<TARGET_OBJECTS:aether_test_rx_applet>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_vfo_widget>
    $<TARGET_OBJECTS:aether_test_dsp_advanced_controls>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_mode_filter_presets>
    $<TARGET_OBJECTS:aether_test_vfo_display_defaults>
    src/gui/FrequencyEntryParser.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_filter_passband_widget>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_slice_label>
    $<TARGET_OBJECTS:aether_test_phase_knob>
    $<TARGET_OBJECTS:aether_test_tuning_indicator_bar>
    $<TARGET_OBJECTS:aether_test_smart_mtr_widget>
    src/gui/SmartMtrConfig.cpp
    $<TARGET_OBJECTS:aether_test_meter_view_controller>
    $<TARGET_OBJECTS:aether_test_adaptive_filter_controls>
)
target_include_directories(nrs_level_range_test PRIVATE src tests)
target_link_libraries(nrs_level_range_test PRIVATE
    aethercore Qt6::Widgets Qt6::Test
)
add_test(NAME nrs_level_range_test COMMAND nrs_level_range_test)

# Client DSP knob dispatch (#6724): each applet knob reaches its engine
# setter through a local object operand.
add_executable(client_dsp_knob_dispatch_test
    tests/client_dsp_knob_dispatch_test.cpp
    $<TARGET_OBJECTS:aether_test_resources>
    src/gui/ClientCompKnob.cpp
    src/gui/ClientCompApplet.cpp
    src/gui/ClientCompCurveWidget.cpp
    src/gui/ClientGateApplet.cpp
    src/gui/ClientGateCurveWidget.cpp
    src/gui/ClientTubeApplet.cpp
    src/gui/ClientTubeCurveWidget.cpp
    src/gui/ClientReverbApplet.cpp
    src/gui/StripReverbPanel.cpp
    src/gui/CfcView.cpp
    src/gui/CompView.cpp
    src/gui/OutputView.cpp
    src/gui/StageControls.cpp
    src/gui/LightCombo.cpp
    src/gui/StageLight.cpp
    src/gui/StageView.cpp
    src/gui/TubeView.cpp
    src/gui/StripTubePanel.cpp
    src/gui/StripCompPanel.cpp
    src/gui/ClientCompEditorCanvas.cpp
    src/gui/ClientCompLimiterButton.cpp
    src/gui/ClientCompMeter.cpp
    src/gui/ClientCompThresholdFader.cpp
    src/gui/ClientPuduApplet.cpp
    src/gui/ClientPuduEditor.cpp
    src/gui/ExciterView.cpp
    src/gui/CrossoverStrip.cpp
    src/gui/MultibandView.cpp
    src/gui/ReverbView.cpp
    src/gui/ClientEqFftAnalyzer.cpp
    src/gui/StripPuduPanel.cpp
    src/gui/PooDooLogo.cpp
    src/gui/ClientLevelMeter.cpp
    src/gui/ClientCfcApplet.cpp
    src/gui/ClientMultibandApplet.cpp
    src/gui/ClientCfcCurveWidget.cpp
    src/gui/StripCfcPanel.cpp
    src/gui/StripMultibandPanel.cpp
    src/gui/EditorFramelessTitleBar.cpp
    src/gui/StageEditorGlass.cpp
    src/gui/GlassGround.cpp
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_canon_window>
)
target_include_directories(client_dsp_knob_dispatch_test PRIVATE src tests)
target_link_libraries(client_dsp_knob_dispatch_test PRIVATE
    aethercore Qt6::Widgets Qt6::Test)
add_test(NAME client_dsp_knob_dispatch_test COMMAND client_dsp_knob_dispatch_test)
set_tests_properties(client_dsp_knob_dispatch_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
set_tests_properties(nrs_level_range_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Default is socket-free. Manual --bridge-fixture opts into a QLocalServer
# named aethersdr-dsp-reset-fixture, never a firmware peer.
add_executable(dsp_parameter_reset_test
    tests/dsp_parameter_reset_test.cpp
    $<TARGET_OBJECTS:aether_test_resources>
    $<TARGET_OBJECTS:aether_test_rx_applet>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_vfo_widget>
    $<TARGET_OBJECTS:aether_test_dsp_advanced_controls>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_mode_filter_presets>
    $<TARGET_OBJECTS:aether_test_vfo_display_defaults>
    src/gui/FrequencyEntryParser.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_filter_passband_widget>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_slice_label>
    $<TARGET_OBJECTS:aether_test_phase_knob>
    $<TARGET_OBJECTS:aether_test_tuning_indicator_bar>
    $<TARGET_OBJECTS:aether_test_smart_mtr_widget>
    src/gui/SmartMtrConfig.cpp
    $<TARGET_OBJECTS:aether_test_meter_view_controller>
    $<TARGET_OBJECTS:aether_test_adaptive_filter_controls>
)
target_include_directories(dsp_parameter_reset_test PRIVATE src)
target_link_libraries(dsp_parameter_reset_test PRIVATE
    aethercore Qt6::Widgets Qt6::Test
)
add_test(NAME dsp_parameter_reset_test
         COMMAND dsp_parameter_reset_test)
set_tests_properties(dsp_parameter_reset_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Socket-free advanced DSP decoder/encoder/model boundary coverage (#6615).
add_executable(dsp_advanced_parameters_test tests/dsp_advanced_parameters_test.cpp)
target_include_directories(dsp_advanced_parameters_test PRIVATE src tests)
target_link_libraries(dsp_advanced_parameters_test PRIVATE aethercore Qt6::Test)
add_test(NAME dsp_advanced_parameters_test COMMAND dsp_advanced_parameters_test)

# Default GUI CTest is socket-free. Opt-in --bridge-fixture binds only our own
# local agent automation bridge, aethersdr-advanced-dsp-fixture; no firmware peer.
add_executable(dsp_advanced_parameters_gui_test
    tests/dsp_advanced_parameters_gui_test.cpp
    $<TARGET_OBJECTS:aether_test_resources>
    $<TARGET_OBJECTS:aether_test_rx_applet>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_vfo_widget>
    $<TARGET_OBJECTS:aether_test_dsp_advanced_controls>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_mode_filter_presets>
    $<TARGET_OBJECTS:aether_test_vfo_display_defaults>
    src/gui/FrequencyEntryParser.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_filter_passband_widget>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_slice_label>
    $<TARGET_OBJECTS:aether_test_phase_knob>
    $<TARGET_OBJECTS:aether_test_tuning_indicator_bar>
    $<TARGET_OBJECTS:aether_test_smart_mtr_widget>
    src/gui/SmartMtrConfig.cpp
    $<TARGET_OBJECTS:aether_test_meter_view_controller>
    $<TARGET_OBJECTS:aether_test_adaptive_filter_controls>
)
target_include_directories(dsp_advanced_parameters_gui_test PRIVATE src)
target_link_libraries(dsp_advanced_parameters_gui_test PRIVATE
    aethercore Qt6::Widgets Qt6::Test
)
add_test(NAME dsp_advanced_parameters_gui_test
         COMMAND dsp_advanced_parameters_gui_test)
set_tests_properties(dsp_advanced_parameters_gui_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Socket-free production-widget lifetime regression coverage (#5568).
add_executable(gui_nested_lifetime_test
    tests/gui_nested_lifetime_test.cpp
    $<TARGET_OBJECTS:aether_test_rx_applet>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_vfo_widget>
    $<TARGET_OBJECTS:aether_test_dsp_advanced_controls>
    $<TARGET_OBJECTS:aether_test_mode_filter_presets>
    $<TARGET_OBJECTS:aether_test_vfo_display_defaults>
    src/gui/FrequencyEntryParser.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_filter_passband_widget>
    $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_slice_label>
    $<TARGET_OBJECTS:aether_test_phase_knob>
    $<TARGET_OBJECTS:aether_test_tuning_indicator_bar>
    $<TARGET_OBJECTS:aether_test_smart_mtr_widget>
    src/gui/SmartMtrConfig.cpp
    $<TARGET_OBJECTS:aether_test_meter_view_controller>
    $<TARGET_OBJECTS:aether_test_adaptive_filter_controls>
    src/gui/NetSchedulerDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
)
target_include_directories(gui_nested_lifetime_test PRIVATE src tests)
target_link_libraries(gui_nested_lifetime_test PRIVATE
    aethercore Qt6::Widgets Qt6::Test
)
add_test(NAME gui_nested_lifetime_test COMMAND gui_nested_lifetime_test)
set_tests_properties(gui_nested_lifetime_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Net Scheduler on CanonWindow (RFC #6226): the workspace shape and canon scope,
# the saved-geometry carry-over, the Remove box's Cancel default, the editor
# and the reminder banner. Socket-free; it never touches a radio.
add_executable(net_scheduler_dialog_test
    tests/net_scheduler_dialog_test.cpp
    src/gui/NetReminderBanner.cpp
    src/gui/NetSchedulerDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_persistent_dialog>   # NetReminderBanner's GlassGround
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
)
target_compile_definitions(net_scheduler_dialog_test PRIVATE AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(net_scheduler_dialog_test PRIVATE src tests)
target_link_libraries(net_scheduler_dialog_test PRIVATE
    aethercore Qt6::Widgets Qt6::Test
)
add_test(NAME net_scheduler_dialog_test COMMAND net_scheduler_dialog_test)
set_tests_properties(net_scheduler_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 60)

# Socket-free capture, editor and saved-preset round trips in the real dialog.
add_executable(net_scheduler_modes_test
    tests/net_scheduler_modes_test.cpp
    src/gui/NetSchedulerDialog.cpp
    $<TARGET_OBJECTS:aether_test_canon_message_box>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
)
target_include_directories(net_scheduler_modes_test PRIVATE src tests)
target_link_libraries(net_scheduler_modes_test PRIVATE
    aethercore Qt6::Widgets Qt6::Test
)
add_test(NAME net_scheduler_modes_test COMMAND net_scheduler_modes_test)
set_tests_properties(net_scheduler_modes_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Injected serial transport and backend only: no sockets, serial ports or RF.
add_executable(kxpa100_tx_controls_test tests/kxpa100_tx_controls_test.cpp
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_tx_applet> $<TARGET_OBJECTS:aether_test_atu_pre_tune_dialog> $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer> $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    src/gui/GlassGround.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>)
target_include_directories(kxpa100_tx_controls_test PRIVATE src tests)
target_link_libraries(kxpa100_tx_controls_test PRIVATE aethercore Qt6::Widgets Qt6::Test)
add_test(NAME kxpa100_tx_controls_test COMMAND kxpa100_tx_controls_test)
set_tests_properties(kxpa100_tx_controls_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(kat500_tx_controls_test tests/kat500_tx_controls_test.cpp
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_tx_applet> $<TARGET_OBJECTS:aether_test_atu_pre_tune_dialog> $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer> $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    src/gui/GlassGround.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>)
target_include_directories(kat500_tx_controls_test PRIVATE src tests)
target_link_libraries(kat500_tx_controls_test PRIVATE aethercore Qt6::Widgets Qt6::Test)
add_test(NAME kat500_tx_controls_test COMMAND kat500_tx_controls_test)
set_tests_properties(kat500_tx_controls_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Direct-only TGXL carrier-first tune coordinator (socket-free, injected transport).
add_executable(tgxl_tx_controller_test tests/tgxl_tx_controller_test.cpp)
target_include_directories(tgxl_tx_controller_test PRIVATE src tests)
target_link_libraries(tgxl_tx_controller_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
set_target_properties(tgxl_tx_controller_test PROPERTIES AUTOMOC ON)
add_test(NAME tgxl_tx_controller_test COMMAND tgxl_tx_controller_test)

add_executable(band_applet_test
    tests/band_applet_test.cpp
    src/gui/BandApplet.cpp
)
target_include_directories(band_applet_test PRIVATE src)
target_link_libraries(band_applet_test PRIVATE
    aethercore Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(band_applet_test PROPERTIES AUTOMOC ON)
add_test(NAME band_applet_test COMMAND band_applet_test)
set_tests_properties(band_applet_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(tx_applet_power_reconciliation_test
    tests/tx_applet_power_reconciliation_test.cpp
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_tx_applet>
    $<TARGET_OBJECTS:aether_test_atu_pre_tune_dialog>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    src/gui/GlassGround.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>)
target_include_directories(tx_applet_power_reconciliation_test PRIVATE src)
target_link_libraries(tx_applet_power_reconciliation_test PRIVATE
    aethercore Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(tx_applet_power_reconciliation_test PROPERTIES AUTOMOC ON)
add_test(NAME tx_applet_power_reconciliation_test
         COMMAND tx_applet_power_reconciliation_test)
set_tests_properties(tx_applet_power_reconciliation_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Two Tone TUNE refuses (menu entry dimmed with a reason, MIDI action and the
# shortcut predicate decline before keying) on a radio with no two-tone
# generator. Same link set as tx_applet_power_reconciliation_test.
add_executable(two_tone_tune_gate_test
    tests/two_tone_tune_gate_test.cpp
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_tx_applet>
    $<TARGET_OBJECTS:aether_test_atu_pre_tune_dialog>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    src/gui/GlassGround.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>)
target_include_directories(two_tone_tune_gate_test PRIVATE src)
target_link_libraries(two_tone_tune_gate_test PRIVATE
    aethercore Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(two_tone_tune_gate_test PROPERTIES AUTOMOC ON)
add_test(NAME two_tone_tune_gate_test
         COMMAND two_tone_tune_gate_test)
set_tests_properties(two_tone_tune_gate_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# #4954: on a TX output the backend cannot meter (the HL2's RF1) the TX
# applet's power and SWR gauges say "not measured" instead of reading 0 W.
# Same link set as two_tone_tune_gate_test; no socket, nothing keyed.
add_executable(tx_output_metering_test
    tests/tx_output_metering_test.cpp
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_tx_applet>
    $<TARGET_OBJECTS:aether_test_atu_pre_tune_dialog>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    src/gui/GlassGround.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>)
target_include_directories(tx_output_metering_test PRIVATE src tests)
target_link_libraries(tx_output_metering_test PRIVATE
    aethercore Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(tx_output_metering_test PROPERTIES AUTOMOC ON)
add_test(NAME tx_output_metering_test
         COMMAND tx_output_metering_test)
set_tests_properties(tx_output_metering_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(phone_tx_filter_numeric_entry_test
    tests/phone_tx_filter_numeric_entry_test.cpp
    src/gui/PhoneApplet.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    src/gui/GuardedSlider.h      # Q_OBJECT in a header with no .cpp — AUTOMOC
)
target_include_directories(phone_tx_filter_numeric_entry_test PRIVATE src)
target_compile_definitions(phone_tx_filter_numeric_entry_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(phone_tx_filter_numeric_entry_test PRIVATE
    aethercore Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(phone_tx_filter_numeric_entry_test PROPERTIES AUTOMOC ON)
add_test(NAME phone_tx_filter_numeric_entry_test
         COMMAND phone_tx_filter_numeric_entry_test)
set_tests_properties(phone_tx_filter_numeric_entry_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(phone_applet_dexp_visibility_test
    tests/phone_applet_dexp_visibility_test.cpp
    src/gui/PhoneApplet.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    src/gui/GuardedSlider.h      # Q_OBJECT in a header with no .cpp — AUTOMOC
)
target_include_directories(phone_applet_dexp_visibility_test PRIVATE src)
target_compile_definitions(phone_applet_dexp_visibility_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(phone_applet_dexp_visibility_test PRIVATE
    aethercore Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(phone_applet_dexp_visibility_test PROPERTIES AUTOMOC ON)
add_test(NAME phone_applet_dexp_visibility_test
         COMMAND phone_applet_dexp_visibility_test)
set_tests_properties(phone_applet_dexp_visibility_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The bridge may switch VOX off with or without TX permission, never on (#6053): the
# VOX button's disarm-only scoped action through the real invoke path, with
# every refusal and the operator's own input pinned. Offscreen, no radio.
add_executable(phone_applet_vox_disarm_test
    tests/phone_applet_vox_disarm_test.cpp
    src/gui/PhoneApplet.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    src/gui/GuardedSlider.h      # Q_OBJECT in a header with no .cpp — AUTOMOC
)
target_include_directories(phone_applet_vox_disarm_test PRIVATE src tests)
target_link_libraries(phone_applet_vox_disarm_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Widgets Qt6::Test
)
set_target_properties(phone_applet_vox_disarm_test PROPERTIES AUTOMOC ON)
add_test(NAME phone_applet_vox_disarm_test COMMAND phone_applet_vox_disarm_test)
set_tests_properties(phone_applet_vox_disarm_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# RF/Tune power are drive, not keying (#5851): every bridge surface sets them
# without TX permission, and the power ceiling bounds them. Real TxApplet and
# TxBandDialog, offscreen, no radio.
add_executable(automation_tx_setpoint_gate_test
    tests/automation_tx_setpoint_gate_test.cpp
    $<TARGET_OBJECTS:aether_test_tx_applet>
    $<TARGET_OBJECTS:aether_test_tx_band_dialog>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>
    $<TARGET_OBJECTS:aether_test_atu_pre_tune_dialog>
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    $<TARGET_OBJECTS:aether_test_frameless_title_bar>
    src/gui/GlassGround.cpp)
target_include_directories(automation_tx_setpoint_gate_test PRIVATE src tests)
# The source root lets it read the MainWindow key-injection wiring it cannot construct.
target_compile_definitions(automation_tx_setpoint_gate_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(automation_tx_setpoint_gate_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Widgets Qt6::Test
)
set_target_properties(automation_tx_setpoint_gate_test PROPERTIES AUTOMOC ON)
add_test(NAME automation_tx_setpoint_gate_test COMMAND automation_tx_setpoint_gate_test)
set_tests_properties(automation_tx_setpoint_gate_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# CW speed entry survives repeated capability limits between keystrokes.
# Real applet/model, offscreen; no radio or sockets.
add_executable(phone_cw_speed_entry_test
    tests/phone_cw_speed_entry_test.cpp
    $<TARGET_OBJECTS:aether_test_phone_cw_applet>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
)
target_include_directories(phone_cw_speed_entry_test PRIVATE src)
target_link_libraries(phone_cw_speed_entry_test PRIVATE
    aethercore Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(phone_cw_speed_entry_test PROPERTIES AUTOMOC ON)
add_test(NAME phone_cw_speed_entry_test COMMAND phone_cw_speed_entry_test)
set_tests_properties(phone_cw_speed_entry_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# PhoneCwApplet — the APF row on the CW face (#4879). Widget-level, offscreen:
# slice rebind must not stack handlers, the capability gate, and the model
# round trip in both directions. No radio, no sockets.
add_executable(phone_cw_applet_apf_test
    tests/phone_cw_applet_apf_test.cpp
    $<TARGET_OBJECTS:aether_test_phone_cw_applet>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
)
target_include_directories(phone_cw_applet_apf_test PRIVATE src)
target_link_libraries(phone_cw_applet_apf_test PRIVATE
    aethercore Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(phone_cw_applet_apf_test PROPERTIES AUTOMOC ON)
add_test(NAME phone_cw_applet_apf_test COMMAND phone_cw_applet_apf_test)
set_tests_properties(phone_cw_applet_apf_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(phone_cw_mic_gain_authority_test
    tests/phone_cw_mic_gain_authority_test.cpp
    $<TARGET_OBJECTS:aether_test_phone_cw_applet>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
)
target_include_directories(phone_cw_mic_gain_authority_test PRIVATE src)
target_compile_definitions(phone_cw_mic_gain_authority_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(phone_cw_mic_gain_authority_test PRIVATE
    aethercore Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(phone_cw_mic_gain_authority_test PROPERTIES AUTOMOC ON)
add_test(NAME phone_cw_mic_gain_authority_test
         COMMAND phone_cw_mic_gain_authority_test)
set_tests_properties(phone_cw_mic_gain_authority_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(phone_cw_level_meter_state_test
    tests/phone_cw_level_meter_state_test.cpp
    $<TARGET_OBJECTS:aether_test_phone_cw_applet>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
)
target_include_directories(phone_cw_level_meter_state_test PRIVATE src)
target_link_libraries(phone_cw_level_meter_state_test PRIVATE
    aethercore Qt6::Core Qt6::Widgets
)
set_target_properties(phone_cw_level_meter_state_test PROPERTIES AUTOMOC ON)
add_test(NAME phone_cw_level_meter_state_test
         COMMAND phone_cw_level_meter_state_test)
set_tests_properties(phone_cw_level_meter_state_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The radio's voice-stage gauges (#7524): MeterModel routing of TX:EQPEAK,
# TX:LEVELERGAIN and TX:CFCGAIN, and the Phone applet's gauges for them.
add_executable(tx_stage_gauges_test
    tests/tx_stage_gauges_test.cpp
    $<TARGET_OBJECTS:aether_test_phone_cw_applet>
    src/gui/TxProcApplet.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
)
target_include_directories(tx_stage_gauges_test PRIVATE src tests)
target_link_libraries(tx_stage_gauges_test PRIVATE
    aethercore Qt6::Core Qt6::Widgets
)
set_target_properties(tx_stage_gauges_test PROPERTIES AUTOMOC ON)
add_test(NAME tx_stage_gauges_test
         COMMAND tx_stage_gauges_test)
set_tests_properties(tx_stage_gauges_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The HL2 TX proc applet against the real backend's txprocessing.* verbs:
# visibility, writes and read-back, refused while keyed, owner chips per
# source, dim-never-hide, accessibility; P/CW's Source line and AetherTX's
# "In use by the radio" row. Socket-free, nothing keyed.
add_executable(tx_proc_applet_test
    tests/tx_proc_applet_test.cpp
    src/gui/TxProcApplet.cpp
    $<TARGET_OBJECTS:aether_test_phone_cw_applet>
    src/gui/StageTabBar.cpp
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
)
target_include_directories(tx_proc_applet_test PRIVATE src tests)
target_link_libraries(tx_proc_applet_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Widgets Qt6::Test
)
set_target_properties(tx_proc_applet_test PROPERTIES AUTOMOC ON)
add_test(NAME tx_proc_applet_test COMMAND tx_proc_applet_test)
set_tests_properties(tx_proc_applet_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# AetherTX's AetherVoice control, through the real window. Socket-free.
add_executable(tx_aether_voice_ui_test
    tests/tx_aether_voice_ui_test.cpp
    src/gui/AetherTxSettingsDialog.cpp
    src/gui/AetherialAudioStrip.cpp
    src/gui/ClientCompEditorCanvas.cpp
    src/gui/ClientCompCurveWidget.cpp
    src/gui/ClientCompKnob.cpp
    src/gui/ClientCompLimiterButton.cpp
    src/gui/ClientCompMeter.cpp
    src/gui/ClientCompThresholdFader.cpp
    src/gui/ClientEqApplet.cpp
    src/gui/ClientEqCurveWidget.cpp
    src/gui/ClientEqEditorCanvas.cpp
    src/gui/ClientEqFftAnalyzer.cpp
    src/gui/ClientEqIconRow.cpp
    src/gui/ClientEqOutputFader.cpp
    src/gui/ClientEqParamRow.cpp
    src/gui/ClientLevelMeter.cpp
    src/gui/ClientTubeCurveWidget.cpp
    src/gui/CompactMetrics.cpp
    src/gui/EditorFramelessTitleBar.cpp
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    src/gui/PooDooLogo.cpp
    src/gui/StagePage.cpp
    src/gui/StageTabBar.cpp
    src/gui/StripCompPanel.cpp
    src/gui/StripEqPanel.cpp
    src/gui/StripFinalOutputPanel.cpp
    src/gui/StripPuduPanel.cpp
    src/gui/ClientCfcCurveWidget.cpp
    src/gui/StripCfcPanel.cpp
    src/gui/StripMultibandPanel.cpp
    src/gui/AetherVoiceDial.cpp
    src/gui/StripAetherVoicePanel.cpp
    src/gui/StripReverbPanel.cpp
    src/gui/CfcView.cpp
    src/gui/CompView.cpp
    src/gui/OutputView.cpp
    src/gui/EqView.cpp
    src/gui/ExciterView.cpp
    src/gui/CrossoverStrip.cpp
    src/gui/MultibandView.cpp
    src/gui/ReverbView.cpp
    src/gui/StageControls.cpp
    src/gui/LightCombo.cpp
    src/gui/StageLight.cpp
    src/gui/StageView.cpp
    src/gui/TubeView.cpp
    src/gui/StripTubePanel.cpp
    src/gui/StripWaveformPanel.cpp
    src/gui/WaveformScopeModel.cpp
    src/gui/WaveformWidget.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_resources>
)
target_compile_definitions(tx_aether_voice_ui_test PRIVATE
    AETHER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(tx_aether_voice_ui_test PRIVATE src tests)
target_link_libraries(tx_aether_voice_ui_test PRIVATE aethercore Qt6::Widgets Qt6::Test)
add_test(NAME tx_aether_voice_ui_test COMMAND tx_aether_voice_ui_test)
set_tests_properties(tx_aether_voice_ui_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The pictures on AetherTX's stage pages. Socket-free.
add_executable(tx_showcase_ui_test
    tests/tx_showcase_ui_test.cpp
    src/gui/ClientCompCurveWidget.cpp
    src/gui/ClientCompEditorCanvas.cpp
    src/gui/ClientCompKnob.cpp
    src/gui/ClientCompLimiterButton.cpp
    src/gui/ClientCompMeter.cpp
    src/gui/ClientCompThresholdFader.cpp
    src/gui/ClientEqCurveWidget.cpp
    src/gui/ClientEqEditorCanvas.cpp
    src/gui/ClientEqFftAnalyzer.cpp
    src/gui/ClientEqIconRow.cpp
    src/gui/ClientEqOutputFader.cpp
    src/gui/ClientEqParamRow.cpp
    src/gui/ClientLevelMeter.cpp
    src/gui/ClientTubeCurveWidget.cpp
    src/gui/CfcView.cpp
    src/gui/ClientCfcCurveWidget.cpp
    src/gui/CompView.cpp
    src/gui/OutputView.cpp
    src/gui/EqView.cpp
    src/gui/ExciterView.cpp
    src/gui/CrossoverStrip.cpp
    src/gui/MultibandView.cpp
    src/gui/ReverbView.cpp
    src/gui/EditorFramelessTitleBar.cpp
    src/gui/PooDooLogo.cpp
    src/gui/StageControls.cpp
    src/gui/LightCombo.cpp
    src/gui/StageLight.cpp
    src/gui/StageView.cpp
    src/gui/StripCompPanel.cpp
    src/gui/StripEqPanel.cpp
    src/gui/StripFinalOutputPanel.cpp
    $<TARGET_OBJECTS:aether_test_canon_window>
    $<TARGET_OBJECTS:aether_test_modem_chrome>
    src/gui/StripCfcPanel.cpp
    src/gui/StripMultibandPanel.cpp
    src/gui/StripPuduPanel.cpp
    src/gui/StripReverbPanel.cpp
    src/gui/StripTubePanel.cpp
    src/gui/TubeView.cpp
    $<TARGET_OBJECTS:aether_test_resources>
    src/gui/ClientChainWidget.cpp)
target_include_directories(tx_showcase_ui_test PRIVATE src tests)
target_link_libraries(tx_showcase_ui_test PRIVATE aethercore Qt6::Widgets Qt6::Test)
add_test(NAME tx_showcase_ui_test COMMAND tx_showcase_ui_test)
set_tests_properties(tx_showcase_ui_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# AetherRX's pictures: the noise reduction's two spectra show the same moment,
# the gate's curve is the gate's, and the pages' controls do what
# they did in the plain look. No radio, no audio device, isolated settings.
add_executable(rx_showcase_ui_test
    tests/rx_showcase_ui_test.cpp
    src/gui/ClientCompKnob.cpp
    src/gui/ClientCompMeter.cpp
    src/gui/ClientCompThresholdFader.cpp
    src/gui/ClientCompLimiterButton.cpp
    src/gui/ClientEqCurveWidget.cpp
    src/gui/ClientEqFftAnalyzer.cpp
    src/gui/ClientGateCurveWidget.cpp
    src/gui/ClientGateLevelView.cpp
    src/gui/ClientLevelMeter.cpp
    src/gui/EditorFramelessTitleBar.cpp
    src/gui/AetherAgcView.cpp
    src/gui/DiversityLevelsView.cpp
    src/gui/DiversityView.cpp
    src/gui/AgcKneeView.cpp
    src/gui/GateView.cpp
    src/gui/NrView.cpp
    src/gui/StageControls.cpp
    src/gui/StageLight.cpp
    src/gui/StageView.cpp
    src/gui/StripAgcPanel.cpp
    src/gui/StripDiversityPanel.cpp
    src/gui/StripGatePanel.cpp
    src/gui/StripRxOutputPanel.cpp
    $<TARGET_OBJECTS:aether_test_resources>
)
target_include_directories(rx_showcase_ui_test PRIVATE src tests)
target_link_libraries(rx_showcase_ui_test PRIVATE aethercore Qt6::Widgets Qt6::Test)
add_test(NAME rx_showcase_ui_test COMMAND rx_showcase_ui_test)
set_tests_properties(rx_showcase_ui_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The Phone and CW ALC bars end at the tick of the value they show (#6228).
# Rendered offscreen and read back by pixel: filledFraction() cannot tell a
# left-anchored bar from a right-anchored one.
add_executable(phone_cw_alc_gauge_fill_test
    tests/phone_cw_alc_gauge_fill_test.cpp
    $<TARGET_OBJECTS:aether_test_phone_cw_applet>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
)
target_include_directories(phone_cw_alc_gauge_fill_test PRIVATE src)
target_link_libraries(phone_cw_alc_gauge_fill_test PRIVATE
    aethercore Qt6::Core Qt6::Gui Qt6::Widgets
)
set_target_properties(phone_cw_alc_gauge_fill_test PROPERTIES AUTOMOC ON)
add_test(NAME phone_cw_alc_gauge_fill_test
         COMMAND phone_cw_alc_gauge_fill_test)
set_tests_properties(phone_cw_alc_gauge_fill_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# +ACC dims with an announced reason where the radio's inputs cannot be
# selected (hasSelectableMicInputs=false). Same link set as the level-meter test.
add_executable(phone_cw_acc_availability_test
    tests/phone_cw_acc_availability_test.cpp
    $<TARGET_OBJECTS:aether_test_phone_cw_applet>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
)
target_include_directories(phone_cw_acc_availability_test PRIVATE src)
target_link_libraries(phone_cw_acc_availability_test PRIVATE
    aethercore Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(phone_cw_acc_availability_test PROPERTIES AUTOMOC ON)
add_test(NAME phone_cw_acc_availability_test
         COMMAND phone_cw_acc_availability_test)
set_tests_properties(phone_cw_acc_availability_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# MON and VOX dim with an announced reason on a radio that declares no
# txMonitorControl / voxControl (HL2). Same link set as the +ACC test.
add_executable(phone_mon_vox_availability_test
    tests/phone_mon_vox_availability_test.cpp
    src/gui/PhoneApplet.cpp
    $<TARGET_OBJECTS:aether_test_phone_cw_applet>
    $<TARGET_OBJECTS:aether_test_drag_value_popup>
    src/gui/GuardedSlider.h      # Q_OBJECT in a header with no .cpp — AUTOMOC
)
target_include_directories(phone_mon_vox_availability_test PRIVATE src)
target_link_libraries(phone_mon_vox_availability_test PRIVATE
    aethercore Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(phone_mon_vox_availability_test PROPERTIES AUTOMOC ON)
add_test(NAME phone_mon_vox_availability_test
         COMMAND phone_mon_vox_availability_test)
set_tests_properties(phone_mon_vox_availability_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(container_manager_test
    tests/container_manager_test.cpp
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    src/gui/containers/ContainerManager.cpp
    src/gui/containers/ContainerTitleBar.cpp
    src/gui/containers/ContainerWidget.cpp
    src/gui/containers/FloatingContainerWindow.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(container_manager_test PRIVATE src)
target_link_libraries(container_manager_test PRIVATE
    Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(container_manager_test PROPERTIES AUTOMOC ON)
add_test(NAME container_manager_test COMMAND container_manager_test)
set_tests_properties(container_manager_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(container_nesting_test
    tests/container_nesting_test.cpp
    $<TARGET_OBJECTS:aether_test_frameless_resizer>
    src/gui/containers/ContainerManager.cpp
    src/gui/containers/ContainerTitleBar.cpp
    src/gui/containers/ContainerWidget.cpp
    src/gui/containers/FloatingContainerWindow.cpp
    $<TARGET_OBJECTS:aether_test_settings>
    $<TARGET_OBJECTS:aether_test_theme_manager>
    $<TARGET_OBJECTS:aether_test_theme_seed>
    $<TARGET_OBJECTS:aether_test_log_manager>
    $<TARGET_OBJECTS:aether_test_async_log_writer>
)
target_include_directories(container_nesting_test PRIVATE src)
target_link_libraries(container_nesting_test PRIVATE
    Qt6::Core Qt6::Widgets Qt6::Test
)
set_target_properties(container_nesting_test PROPERTIES AUTOMOC ON)
add_test(NAME container_nesting_test COMMAND container_nesting_test)
set_tests_properties(container_nesting_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Manual integration clients — require a running AetherSDR instance (CAT ports
# enabled for the CAT ones). Not in the default build or ctest; build by name:
#   ninja -C build rigctld_test CAT_TS-2000_test CAT_Flex_test
#   ./build/rigctld_test [--host HOST] [--port PORT] [--ptt] [--cw]
#   ./build/CAT_TS-2000_test  [--host HOST] [--port PORT] [--ptt] [--cw] [--pty PATH]
#   ./build/CAT_Flex_test     [--host HOST] [--port PORT] [--ptt] [--cw] [--pty PATH]
# not registered: manual client requiring a running rigctld endpoint.
add_executable(rigctld_test EXCLUDE_FROM_ALL
    tests/rigctld_test.cpp
)
target_include_directories(rigctld_test PRIVATE src)
target_link_libraries(rigctld_test PRIVATE Qt6::Core Qt6::Network)

# not registered: manual client requiring a TCP or serial CAT endpoint.
add_executable(CAT_TS-2000_test EXCLUDE_FROM_ALL
    tests/CAT_TS-2000_test.cpp
)
target_include_directories(CAT_TS-2000_test PRIVATE src)
target_link_libraries(CAT_TS-2000_test PRIVATE Qt6::Core Qt6::Network)

# not registered: manual client requiring a TCP or serial Flex CAT endpoint.
add_executable(CAT_Flex_test EXCLUDE_FROM_ALL
    tests/CAT_Flex_test.cpp
)
target_include_directories(CAT_Flex_test PRIVATE src)
target_link_libraries(CAT_Flex_test PRIVATE Qt6::Core Qt6::Network)

# RADE V2 RX ingest (RFC §7.1 X1/X2/E3). X2 is the reason this exists: the
# inbound I/Q is CONJUGATE, and feeding the modem A+jB mirrors the spectrum
# with no error, no level change and no rate change — it just never decodes.
# Socket-free: outbound packets go to a sink.
add_executable(flex_waveform_stream_test tests/flex_waveform_stream_test.cpp)
target_include_directories(flex_waveform_stream_test PRIVATE src)
target_link_libraries(flex_waveform_stream_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Test)
set_target_properties(flex_waveform_stream_test PROPERTIES AUTOMOC ON)
add_test(NAME flex_waveform_stream_test COMMAND flex_waveform_stream_test)

# RADE V2 transport + TX pump (RFC §7.1 T1/T2/T3/T8). T3 is why this exists:
# there is no free-running transmit clock, so the ~120 ms EOO tail cannot go
# out on the normal path — it needs synthesized ticks. A test that keys,
# waits, and unkeys passes with the whole mechanism deleted, so the guards
# assert ticks continue with INBOUND STOPPED. Socket-free: packets are injected.
add_executable(flex_waveform_transport_test tests/flex_waveform_transport_test.cpp)
target_include_directories(flex_waveform_transport_test PRIVATE src)
target_link_libraries(flex_waveform_transport_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Test)
set_target_properties(flex_waveform_transport_test PROPERTIES AUTOMOC ON)
add_test(NAME flex_waveform_transport_test COMMAND flex_waveform_transport_test)
set_tests_properties(flex_waveform_transport_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# FlexBackend owns the hosted waveform: the wire sequence through the seam, the
# refusals that keep a malformed spec off the wire, a reply landing after close,
# and a backend destroyed with a waveform open. Socket: the backend binds its own
# UDP port, picked by the OS; no test sends to it.
add_executable(flex_waveform_session_test tests/flex_waveform_session_test.cpp)
target_include_directories(flex_waveform_session_test PRIVATE src)
target_link_libraries(flex_waveform_session_test PRIVATE
    aethercore Qt6::Core Qt6::Network Qt6::Test)
set_target_properties(flex_waveform_session_test PROPERTIES AUTOMOC ON)
add_test(NAME flex_waveform_session_test COMMAND flex_waveform_session_test)
set_tests_properties(flex_waveform_session_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

if(RADE_V2_FOUND)
    # RADEV2Engine — the codec core (RFC §7.1 T9). Three silent failures live
    # here: the TX upsampler's transition band (default = 297 ms of filter
    # memory against a 120 ms EOO), the missing flush() that strands the last
    # 8.6 ms of it, and flush()'s terminality — skip the reset() in beginTx()
    # and the FIRST over is perfect while every one after it is silent.
    add_executable(rade_v2_engine_test tests/rade_v2_engine_test.cpp)
    target_include_directories(rade_v2_engine_test PRIVATE src ${RADE_V2_DIR}/src ${RADE_V2_TEXT_DIR}/pipeline)
    target_link_libraries(rade_v2_engine_test PRIVATE aethercore Qt6::Core Qt6::Test)
    set_target_properties(rade_v2_engine_test PROPERTIES AUTOMOC ON)
    add_test(NAME rade_v2_engine_test COMMAND rade_v2_engine_test)

    # RAD2's mode identity and the four §10.4 GUI classifications. Found OTA
    # against a stock client before any RAD2 code existed: squelch auto-arms and
    # gates decode, the adaptive notch chews OFDM carriers, and a width preset
    # clips half the modem. All three present as "the codec doesn't work", and a
    # code reviewer reading a list of mode strings cannot see what is missing
    # from it. Does not link the GUI — the classifiers are header-only.
    add_executable(rade_v2_mode_identity_test tests/rade_v2_mode_identity_test.cpp)
    target_include_directories(rade_v2_mode_identity_test PRIVATE src)
    target_link_libraries(rade_v2_mode_identity_test PRIVATE
        aethercore Qt6::Core Qt6::Test)
    set_target_properties(rade_v2_mode_identity_test PROPERTIES AUTOMOC ON)
    add_test(NAME rade_v2_mode_identity_test COMMAND rade_v2_mode_identity_test)

    # The codec↔transport seam, wired as RadeV2Controller wires it, with the engine
    # on a REAL worker thread. The seam carries std::vector<float> across a
    # queued connection: if the metatype is unresolvable, Qt drops the call at
    # runtime with a warning and the slot is never invoked — no audio, no
    # error. A same-thread test uses direct connections and cannot see that.
    # Socket-free: packets are injected.
    add_executable(rade_v2_seam_test tests/rade_v2_seam_test.cpp)
    target_include_directories(rade_v2_seam_test PRIVATE src ${RADE_V2_DIR}/src)
    target_link_libraries(rade_v2_seam_test PRIVATE
        aethercore Qt6::Core Qt6::Network Qt6::Test)
    set_target_properties(rade_v2_seam_test PROPERTIES AUTOMOC ON)
    add_test(NAME rade_v2_seam_test COMMAND rade_v2_seam_test)
    set_tests_properties(rade_v2_seam_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    # The controller between the codec, the backend and the operator's PTT: the
    # unkey is held only for a RAD2 over, and always let go. Socket-free.
    add_executable(rade_v2_controller_test tests/rade_v2_controller_test.cpp)
    target_include_directories(rade_v2_controller_test PRIVATE src tests)
    target_link_libraries(rade_v2_controller_test PRIVATE
        aethercore Qt6::Widgets Qt6::Test)
    set_target_properties(rade_v2_controller_test PROPERTIES AUTOMOC ON)
    add_test(NAME rade_v2_controller_test COMMAND rade_v2_controller_test)
    set_tests_properties(rade_v2_controller_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    # Offline decoder for RADE V2 recordings, the only way to check a transmission that was
    # received somewhere else (a websdr, a second station, an old recording).
    # Not a test: it takes a file and reports, so it is built but never run by
    # ctest.
    add_executable(rade_v2_decode_wav tools/rade_v2_decode_wav.cpp)
    target_include_directories(rade_v2_decode_wav PRIVATE src ${RADE_V2_DIR}/src ${RADE_V2_TEXT_DIR}/pipeline)
    target_link_libraries(rade_v2_decode_wav PRIVATE aethercore Qt6::Core)

    # Bench counterpart to the decoder: real speech through our own chain with
    # no radio in it. Answers "is our chain healthy?" independently of any link,
    # which is the question an OTA failure cannot distinguish on its own.
    # Also not a test — it takes a file and reports.
    add_executable(rade_v2_loopback tools/rade_v2_loopback.cpp)
    target_include_directories(rade_v2_loopback PRIVATE src ${RADE_V2_DIR}/src ${RADE_V2_TEXT_DIR}/pipeline)
    target_link_libraries(rade_v2_loopback PRIVATE aethercore Qt6::Core)
endif()

# ── Settings store (RFC #4603) ───────────────────────────────────────────────
# Every standalone test/tool target that takes $<TARGET_OBJECTS:aether_test_settings>
# (rather than linking aethercore) needs the vendored SQLite engine.
# Conditional targets are guarded with if(TARGET ...).
# Real applet with injected receive capabilities; no sockets/audio devices.
if(NOT WIN32)
    add_executable(dax_receive_applet_test tests/dax_receive_applet_test.cpp
        src/gui/DaxApplet.cpp src/gui/MeterSlider.h $<TARGET_OBJECTS:aether_test_drag_value_popup>
        $<TARGET_OBJECTS:aether_test_slice_label> $<TARGET_OBJECTS:aether_test_slice_color_manager>
        $<TARGET_OBJECTS:aether_test_control_availability_registry>)
    target_include_directories(dax_receive_applet_test PRIVATE src tests)
    target_link_libraries(dax_receive_applet_test PRIVATE aetherdesktop_support Qt6::Widgets)
    add_test(NAME dax_receive_applet_test COMMAND dax_receive_applet_test)
    set_tests_properties(dax_receive_applet_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

# Socket-free DAX ownership: production encoder, model/bridge handler and PCM
# packetizers with injected observations/replies; no firmware peer or listener.
add_executable(dax_tx_backend_test tests/dax_tx_backend_test.cpp)
target_include_directories(dax_tx_backend_test PRIVATE src tests)
target_link_libraries(dax_tx_backend_test PRIVATE aethercore Qt6::Core)
add_test(NAME dax_tx_backend_test COMMAND dax_tx_backend_test)

add_executable(dax_tx_ownership_test tests/dax_tx_ownership_test.cpp)
target_include_directories(dax_tx_ownership_test PRIVATE src tests)
target_link_libraries(dax_tx_ownership_test PRIVATE aethercore Qt6::Core Qt6::Network)
add_test(NAME dax_tx_ownership_test COMMAND dax_tx_ownership_test)

add_executable(dax_tx_media_context_test tests/dax_tx_media_context_test.cpp)
target_include_directories(dax_tx_media_context_test PRIVATE src tests)
target_link_libraries(dax_tx_media_context_test PRIVATE aethercore Qt6::Core)
add_test(NAME dax_tx_media_context_test COMMAND dax_tx_media_context_test)

add_executable(dax_tx_applet_test tests/dax_tx_applet_test.cpp
    src/gui/DaxApplet.cpp src/gui/MeterSlider.h $<TARGET_OBJECTS:aether_test_drag_value_popup>
    $<TARGET_OBJECTS:aether_test_slice_label> $<TARGET_OBJECTS:aether_test_slice_color_manager>
    $<TARGET_OBJECTS:aether_test_control_availability_registry>)
target_include_directories(dax_tx_applet_test PRIVATE src tests)
target_link_libraries(dax_tx_applet_test PRIVATE aetherdesktop_support Qt6::Widgets)
add_test(NAME dax_tx_applet_test COMMAND dax_tx_applet_test)
set_tests_properties(dax_tx_applet_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

if(TARGET Qt6::WebSockets)
    add_executable(tci_applet_test tests/tci_applet_test.cpp
        src/gui/TciApplet.cpp src/gui/MeterSlider.h $<TARGET_OBJECTS:aether_test_drag_value_popup>
        $<TARGET_OBJECTS:aether_test_slice_label> $<TARGET_OBJECTS:aether_test_slice_color_manager>
        $<TARGET_OBJECTS:aether_test_control_availability_registry>)
    target_include_directories(tci_applet_test PRIVATE src tests)
    target_link_libraries(tci_applet_test PRIVATE aetherdesktop_support Qt6::Widgets Qt6::Test)
    add_test(NAME tci_applet_test COMMAND tci_applet_test)
    set_tests_properties(tci_applet_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(tci_rx_applet_test tests/tci_rx_applet_test.cpp
        src/gui/TciApplet.cpp src/gui/MeterSlider.h $<TARGET_OBJECTS:aether_test_drag_value_popup>
        $<TARGET_OBJECTS:aether_test_slice_label> $<TARGET_OBJECTS:aether_test_slice_color_manager>
        $<TARGET_OBJECTS:aether_test_control_availability_registry>)
    target_include_directories(tci_rx_applet_test PRIVATE src tests)
    target_link_libraries(tci_rx_applet_test PRIVATE aetherdesktop_support Qt6::Widgets Qt6::Test)
    add_test(NAME tci_rx_applet_test COMMAND tci_rx_applet_test)
    set_tests_properties(tci_rx_applet_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

set(AETHER_SETTINGS_CONSUMERS
    tx_linearity_panel_test
    tx_linearity_picture_test
    tx_linearity_model_test
    on_air_monitor_test
    recording_sender_test
    tx_linearity_settings_test
    passive_amp_model_test
    passive_amp_gui_test
    passive_amp_peripherals_test
    status_bar_clock_test
    connection_panel_rtl_server_test
    spot_feed_silence_test
    hl2_codec_mic_test
    adaptive_throttle_echo_order_test
    dsp_advanced_parameters_test
    dsp_advanced_parameters_gui_test
    automation_pan_close_reason_test
    flex_wan_session_test
    flex_command_session_test
    flex_lan_session_test
    flex_receive_path_test
    flex_setup_observation_test
    session_control_test
    audio_control_routing_test
    dax_tx_backend_test
    dax_tx_ownership_test
    dax_tx_media_context_test
    dax_tx_applet_test
    bandstack_cat_controls_test
    two_tone_tune_gate_test
    tx_output_metering_test
    icom_dual_receiver_test
    icom_dpd_test
    update_controller_test
    update_installer_test
    update_stager_test
    ulanzi_dial_mapper_dialog_test
    mqtt_settings_dialog_test
    flex_readonly_metadata_test
    otrsp_protocol_test
    otrsp_port_test
    cat_input_limits_test
    otrsp_applet_test
    connection_workspace_test
    dsp_parameter_reset_test
    cw_rx_model_test
    asr_native_receiver_test
    gps_fix_state_test
    dax_receive_applet_test
    graphic_eq_persistence_test
    hl2_discovery_logging_test
    hl2_directed_discovery_test
    reroute_dead_controls_test
    cat_freedv_mode_tokens_test
    tci_rx_volume_test
    hl2_bandstack_digital_agc_test
    tci_sql_level_test
    tci_spot_lifetime_test
    tci_hw_sensors_test
    hl2_pan_center_range_test
    tci_agc_gain_test
    radio_model_client_state_test
    pan_control_routing_test
    radiomodel_spot_status_test
    squelch_level_scale_test
    hl2_pan_create_async_test
    hl2_session_memory_test
    hl2_puresignal_state_test
    anan_backend_test
    anan_noise_blanker_readback_test
    noise_blanker_kind_model_test
    slice_nb_emit_test
    automation_nb2_capability_test
    tci_rx_audio_test
    tci_extension_set_test
    tci_extension_zero_traffic_test
    tci_ext_hl2_hw_test
    tci_ext_tx_passband_test
    tci_ext_rx_gain_test
    tci_ext_antennas_test
    tci_ext_span_test
    tci_ext_tx_power_max_test
    tci_applet_test
    tci_rx_applet_test
    tci_host_iq_test
    bandscope_trace_render_test
    decoder_audio_routing_test
    ax25_receive_model_test
    tuning_estimator_test
    rtl_aprs_receive_test
    cw_pcm_consumer_test
    noise_floor_auto_adjust_gate_test
    qso_recorder_rates_test
    qso_recorder_playback_lifecycle_test
    vfo_display_defaults_test
    audio_engine_rates_test
    audio_engine_pcm_lifetime_test
    audio_engine_tx_input_missing_test
    audio_engine_mic_capture_peak_test
    nnr_external_source_test
    nnr_model_publication_test
    automation_nnr_probe_test
    pcm_compatibility_test
    firmware_close_dialog_test
    flex_control_visibility_test
    radio_setup_no_transient_window_test
    radio_setup_region_field_test
    radio_setup_tx_timing_fields_test
    radio_setup_label_theme_token_test
    radio_setup_window_size_test
    radio_setup_pair_grid_test
    radio_setup_max_power_field_test
    radio_setup_recording_mode_dim_test
    radio_setup_headphone_output_gate_test
    hl2_codec_suggestion_dialog_test
    hl2_ioboard_status_dialog_test
    radio_setup_show_tx_waterfall_test
    atu_seam_gate_test
    client_transverter_seam_test
    transmit_seam_drop_notice_test
    model_control_routing_test
    radiomodel_pan_id_mapping_test
    radio_nickname_test
    radio_setup_control_routing_test
    desktop_utility_routing_test
    radio_setup_operations_test
    stored_control_routing_test
    stored_control_dialogs_test
    nrs_level_range_test
    tune_output_control_test
    tune_output_dialog_test
    rc28_mapping_dialog_test
    pan_display_drop_notice_test
    backend_capability_revision_test
    flex_radio_observation_test
    icom_panadapter_capacity_test
    backend_receive_contract_test
    receive_intent_routing_test
    auto_agc_threshold_test
    auto_agc_threshold_gui_test
    radio_capacity_declaration_test
    extension_namespace_gate_test
    control_availability_registry_test
    phone_mon_vox_availability_test
    dax_iq_rate_limits_test
    offline_health_registry_test
    rigctl_host_cw_text_test
    tx_operation_integration_test
    tx_routing_policy_test
    flex_cw_controls_test
    tune_inhibit_restore_test
    transmit_services_test
    rtty_transmit_test
    rtty_tx_stream_test
    key_objection_gate_test
    tx_audio_context_test
    flex_tx_audio_test
    backend_slice_lifecycle_test
    slice_lifecycle_routing_test
    waterfall_time_marker_settings_test
    extended_tnf_settings_test
    update_settings_test
    update_checker_test
    updates_window_test
    client_display_settings_test
    client_display_pan_settings_test
    spectrum_overlay_fft_fps_bounds_test
    spectrum_overlay_scrollback_test
    spectrum_overlay_memory_layout_test
    gui_nested_lifetime_test
    net_scheduler_modes_test
    rx_applet_squelch_reconciliation_test
    vfo_meter_overlay_invalidation_test
    vfo_dax_reserved_test
    fm_filter_controls_test
    rx_filter_preset_cycle_test
    wfm_controls_test
    spectrum_confirmed_geometry_test
    panadapter_dbm_range_test
    panadapter_late_packet_test
    flex_slice_mode_intent_test
    rtl_slice_settings_test
    rtl_device_settings_test
    rtl_receiver_settings_widget_test
    rtl_runtime_settings_test
    rtl_device_controls_test
    rtl_model_acceptance_test
    slice_apf_agc_off_seam_test
    hl2_apf_agc_off_test
    show_tx_in_waterfall_client_flag_test
    automation_persist_diagnostics_test
    map_live_update_test
    weather_radar_loading_test
    hl2_gain_restore_test
    hl2_rx_only_tx_chain_test
    hl2_automation_no_tx_gate_test
    serial_output_line_test
    serial_cw_key_baseline_test
    serial_open_state_test
    serial_win32_close_test
    hl2_receive_only_mode_key_test
    hl2_persist_restart_test
    hl2_tx_mode_reconnect_test
    hl2_persist_two_radios_test
    hl2_rit_xit_test
    hl2_rtty_receive_test
    hl2_tx_route_test
    hl2_rx_gain_during_tx_test
    independent_tx_antenna_test
    slice_rit_xit_seam_test
    hl2_rx_antenna_test
    hl2_tx_gate_test
    hl2_cw_edge_timing_test
    hl2_cw_gui_stall_test
    hl2_cw_element_completion_test
    hl2_pan_limits_declaration_test
    hl2_fm_controls_declaration_test
    hl2_rx_dsp_declaration_test
    tx_processing_settings_test
    hl2_mode_vocabulary_test
    hl2_client_side_spots_declaration_test
    receive_only_client_side_spots_test
    hl2_gain_split_test
    hl2_auto_gain_law_test
    hl2_adc_age_gate_test
    icom_identity_test
    icom_control_profile_test
    icom_modulation_routing_test
    control_resource_service_test
    flex_display_observation_test
    pan_rf_gain_seed_test
    control_slice_frequency_test
    control_receive_test
    app_control_host_test
    control_telemetry_test
    control_front_end_overload_test
    aetherd_discovery_startup_test
    automation_bridge_start_outcome_test
    slice_label_test
    split_qsy_settings_test
    ulanzi_mapping_migration_test
    modem_chrome_test
    comp_makeup_fader_test
    stage_tab_bar_drag_test
    aether_tx_profiles_test
    tx_chain_settings_test
    aether_rx_profiles_test
    theme_manager_test
    hgauge_a11y_test
    client_eq_smoothing_test
    hgauge_hover_popup_test
    relay_bar_a11y_test
    hgauge_range_test
    spectrum_overlay_wheel_guard_test
    filter_passband_widget_test
    canon_window_test
    callsign_lookup_dialog_test
    radio_health_dialog_test
    whats_new_dialog_test
    profile_import_export_dialog_test
    midi_mapping_dialog_test
    support_dialog_test
    radio_message_presenter_test
    radiomodel_tx_filter_loss_test
    issue_report_dialog_test
    theme_editor_dialog_test
    canon_message_box_test
    shortcut_dialog_test
    reset_settings_prompts_test
    canon_surface_test
    kpa500_applet_test
    kxpa100_applet_test
    kat500_applet_test
    kxpa100_advanced_widget_test
    kat500_advanced_widget_test
    panadapter_header_test
    cw_sens_pan_move_test
    theme_seed_test
    panadapter_message_overlay_test
    app_settings_safety_test
    nr2_settings_model_test
    nr2_tx_rx_reset_test
    rn2_settings_model_test
    panadapter_model_rx_antenna_test
    qso_recorder_write_error_test
    qso_recorder_slice_lifetime_test
    qso_recorder_pc_audio_guard_test
    qso_recorder_filename_collision_test
    band_plan_license_filter_test
    band_plan_zoom_test
    kiwisdr_dx_spots_test
    passive_spots_policy_test
    digital_voice_waveform_process_test
    dstar_model_test
    ole_compound_file_test
    copy_assist_settings_dialog_test
    copy_assist_failure_test
    s_meter_geometry_test
    qrz_callsign_test
    shortcut_manager_test
    control_action_registry_test
    shortcut_tooltip_test
    window_shortcut_test
    antenna_alias_test
    mqtt_settings_test
    mqtt_radio_state_test
    ax25_libmodem_shim_test
    ax25_replay
    ax25_session_analyze
    ax25_link_timing_test
    pms_mailbox_test
    aprs_messenger_test
    tnc_terminal_test
    tnc_terminal_widget_test
    ax25_conok_dialog_test
    agwpe_server_test
    cwx_speed_modifier_test
    cwx_drain_watch_test
    cwx_quote_test
    cwx_control_routing_test
    cwx_panel_test
    dvk_panel_test
    local_voice_keyer_test
    generated_audio_transmitter_test
    meter_model_test
    health_applet_test
    meter_applet_capability_test
    meter_applet_voltage_state_test
    meter_applet_supply_availability_test
    perf_telemetry_test
    local_memory_bank_test
    memory_import_test
    transmit_model_apd_test
    help_dialog_test
    swr_sweep_license_dialog_test
    flex_control_dialog_size_test
    aethercontrol_window_test
    multiflex_dashboard_window_test
    nr2_wisdom_window_test
    pan_layout_dialog_size_test
    transmit_model_test
    container_widget_test
    hl2_pc_audio_lock_test
    titlebar_headphone_mute_test
    mixer_control_availability_test
    unified_title_bar_test
    amp_applet_test
    lp500_meter_applet_test
    lp_meter_pill_contrast_test
    lp100a_settings_dialog_test
    container_manager_test
    container_nesting_test
    workspace_canvas_widget_test
    workspace_container_mode_test
    workspace_controller_test
    mini_pan_widget_test
    log_manager_filter_rules_test
    log_manager_file_test
    bandplan_voice_labels_test
    bandplan_usage_resource_test
    vkamp_connection_test
    kpa1500_tracking_state_test
    system_info_dialog_test
    spectrum_overlay_band_highlight_test
    spectrum_overlay_mouse_boundary_test
    spectrum_overlay_dax_availability_test
    spectrum_overlay_auto_rf_gain_refusal_test
    tgxl_panel_widgets_test
    tgxl_direct_protocol_test
    tuner_model_test
    tgxl_docked_parity_test
    tgxl_antenna_names_test
    tgxl_applet_ports_test
    pgxl_direct_protocol_test
    pgxl_panel_test
    peripheral_auth_dialog_test
    peripheral_auth_handshake_test
    automation_sensitive_grab_command_test
    mqtt_applet_lazy_keychain_test
    mqtt_client_no_tls_test
    radiocert_tune_proof_test
)
foreach(_settings_consumer IN LISTS AETHER_SETTINGS_CONSUMERS)
    if(TARGET ${_settings_consumer})
        target_link_libraries(${_settings_consumer} PRIVATE aether_sqlite3)
    endif()
endforeach()

# AutomationServer is desktop support, not engine code. Keep every test that
# instantiates the production bridge linked through the same desktop-only
# library as AetherSDR so moving QtWidgets out of aethercore cannot silently
# leave these harnesses with unresolved bridge symbols.
set(AETHER_AUTOMATION_SERVER_TESTS
    dsp_advanced_parameters_gui_test
    dax_tx_ownership_test
    dax_tx_applet_test
    automation_lab_test
    flex_readonly_metadata_test
    dsp_parameter_reset_test
    nrs_level_range_test
    anan_noise_blanker_readback_test
    automation_cell_test
    automation_boundary_core_test
    automation_boundary_widgets_test
    automation_menu_lookup_test
    automation_sensitive_grab_command_test
    automation_ping_build_identity_test
    automation_gauge_verb_test
    automation_tracedebug_bins_test
    automation_panstats_test
    tracedebug_bins_held_frame_scenario_test
    automation_persist_diagnostics_test
    automation_server_gesture_test
    automation_device_diagnostics_test
    automation_connect_family_test
    automation_tx_watchdog_test
    phone_applet_vox_disarm_test
    automation_tx_setpoint_gate_test
    automation_rn2_probe_test
    automation_nnr_probe_test
    connect_state_model_test
    automation_dsp_backend_readback_test
    automation_pan_close_reason_test
    automation_nb2_capability_test
    backend_slice_lifecycle_test
    tci_automation_test
    reroute_dead_controls_test
    show_tx_in_waterfall_client_flag_test
)
foreach(_automation_test IN LISTS AETHER_AUTOMATION_SERVER_TESTS)
    if(TARGET ${_automation_test})
        target_link_libraries(${_automation_test} PRIVATE aetherdesktop_support)
    endif()
endforeach()

# ── FFTW planner bound for the HL2 / WDSP tests ─────────────────────────────
#
# WDSP builds every FFT with FFTW_PATIENT. The first OpenChannel in a cold
# process therefore spends 20 s (macOS arm64) to 190 s (CI x86_64) measuring
# plans before the test does any work of its own. A CI container starts cold on
# every run, so that cost was paid in full every time and thrown away.
#
# It also could not be fixed by caching the wisdom file. Measured: the app's own
# 38 KB cache made NO difference to wdsp_channel_test (22.8 s warm vs 22.4 s
# cold) because the app's plan set and the tests' plan set are different FFTW
# problems. Only a cache the tests themselves wrote helped (22.4 s -> 2.4 s),
# which a fresh container never has.
#
# So bound the planner instead. These tests assert that the DSP is CORRECT,
# never that it is optimal, and a time-limited plan is still a correct plan.
# WdspChannel reads this var, caps FFTW via fftw_set_timelimit(), and — because
# rushed plans must never reach the cache the real app imports — skips the
# wisdom export entirely while it is set.
#
# Applied to EVERY registered test, not to an hl2_*/wdsp_* name prefix. The
# prefix was the first attempt and it leaked: `automation_connect_wait_phase_test`
# and `transmit_model_test` both drive HL2 DSP without an hl2_ name, so they ran
# unbounded AND exported — observed clobbering a developer's real 38 KB cache
# with an 11 KB test-only one mid-review. Naming is not a reliable proxy for
# what a test opens, and the failure is silent: the suite still passes, it just
# quietly degrades the next real connect.
#
# Blanket application is safe because the variable is read in exactly one place
# (WdspChannel), so it is inert in every test that never opens a channel. That it
# cannot be escaped by a future test, under any name and at any line of this
# file, is not a property of this comment: the cap is applied by a deferred call
# that runs after the last test is declared, and the configure step fails if a
# registered test is left without it (see "Deferred retrofits" below).
#
# To re-check this hasn't regressed:
#   ctest --test-dir build -j8 && \
#     find "$HOME/.cache/aethersdr" -newer build/CMakeCache.txt   # must be empty
set(AETHER_TEST_WISDOM_DIR "${CMAKE_BINARY_DIR}/test-fftw-wisdom")

# The per-plan bound itself. MUST BE SET: it is referenced three times below —
# the ctest ENVIRONMENT property, the compile definition behind
# TestWdspWisdomIsolation.cpp, and through those the AETHER_WDSP_FFTW_TIMELIMIT
# the app reads — and an undefined CMake variable expands to the EMPTY STRING at
# every one of them rather than erroring. WdspChannel treats an empty value as
# "unset" and returns -1.0 (plannerTimeLimitSeconds()), so the planner runs
# fully unbounded and the entire bound is silently inert.
#
# That failure is invisible to the isolation re-check documented above: the
# wisdom REDIRECT still works with the bound dead, so no file appears under
# $HOME/.cache/aethersdr and the check passes. It is also invisible to the test
# suite, which still passes — just slowly. A cold macOS/arm64 measurement of the
# now-retired hl2_backend_test was 124.8 s with the variable undefined and
# 22.5 s with it set here, of which only 2.4 s was CPU. The rest was socket and
# timer waits.
#
# 0.001 s per plan, not per process — FFTW cannot interrupt a measurement in
# progress, so the total still scales with the number of distinct plans.
set(AETHER_TEST_FFTW_TIMELIMIT "0.001" CACHE STRING
    "Seconds FFTW may spend measuring each plan under test (empty = unbounded)")

# Per-thread CPU accounting behind the Runtime Monitor (#2554): percent maths,
# /proc state mapping, ring eviction and peak, the threshold latch, and the
# kernel-name round-trip on the host platform.
add_executable(system_info_test
    tests/system_info_test.cpp
    src/core/SystemInfo.cpp
    src/core/ThreadName.cpp
)
target_include_directories(system_info_test PRIVATE src)
target_link_libraries(system_info_test PRIVATE Qt6::Core)
set_target_properties(system_info_test PROPERTIES AUTOMOC ON)
add_test(NAME system_info_test COMMAND system_info_test)

# #2554 (Memory tab): the collector publishes a process-memory sample on every
# tick through a queued signal; this drives the real thread wiring (moveToThread,
# init on started, the 1.5 s timer) and reads the live process. No socket, no
# radio, no widget.
add_executable(system_info_collector_test
    tests/system_info_collector_test.cpp
    src/core/SystemInfoCollector.cpp
    src/core/SystemInfo.cpp
    src/core/MemoryTelemetry.cpp
    src/core/ThreadName.cpp
)
target_include_directories(system_info_collector_test PRIVATE src)
target_link_libraries(system_info_collector_test PRIVATE Qt6::Core Qt6::Test)
set_target_properties(system_info_collector_test PROPERTIES AUTOMOC ON)
add_test(NAME system_info_collector_test COMMAND system_info_collector_test)

# #2554 (Memory tab): the dialog's bounded memory history and the chart slicing it
# shares with NetworkDiagnosticsDialog (1 s raw to 5 min, bucket averages beyond).
# Header-only class; pure logic, constructed samples; no widget, no socket.
add_executable(memory_history_ring_test
    tests/memory_history_ring_test.cpp
)
target_include_directories(memory_history_ring_test PRIVATE src)
target_link_libraries(memory_history_ring_test PRIVATE Qt6::Core)
add_test(NAME memory_history_ring_test COMMAND memory_history_ring_test)

# #2554 (Overview tab): the CPU counterpart of the memory ring — retention, the
# shared bucket rule, and the window-level top-N selection behind the per-line
# "top threads" chart. Header-only; pure logic, constructed samples; no widget,
# no socket.
add_executable(cpu_history_ring_test
    tests/cpu_history_ring_test.cpp
)
target_include_directories(cpu_history_ring_test PRIVATE src)
target_link_libraries(cpu_history_ring_test PRIVATE Qt6::Core)
add_test(NAME cpu_history_ring_test COMMAND cpu_history_ring_test)

# #2554 (Overview tab): the GUI tick-lag meter's "actual - nominal" arithmetic,
# driven with constructed timestamps through its clock seam. Header-only; no
# timer, no widget, no socket.
add_executable(ui_tick_lag_meter_test
    tests/ui_tick_lag_meter_test.cpp
)
target_include_directories(ui_tick_lag_meter_test PRIVATE src)
target_link_libraries(ui_tick_lag_meter_test PRIVATE Qt6::Core)
add_test(NAME ui_tick_lag_meter_test COMMAND ui_tick_lag_meter_test)

# Startup hardware inventory (#4986): pins the baseline-comparison contracts
# that arm the "CPU below the speech-engine baseline" warning, plus host
# self-consistency of the detection. Compiled with the same baseline define as
# aethercore so the host check exercises the real compiled value.
add_executable(system_inventory_test
    tests/system_inventory_test.cpp
    src/core/SystemInventory.cpp
)
target_include_directories(system_inventory_test PRIVATE src)
target_link_libraries(system_inventory_test PRIVATE Qt6::Core)
if (NOT _aether_ggml_baseline_str STREQUAL "")
    target_compile_definitions(system_inventory_test PRIVATE
        AETHER_GGML_CPU_BASELINE="${_aether_ggml_baseline_str}")
endif()
add_test(NAME system_inventory_test COMMAND system_inventory_test)

# RADE V2 receive phase accumulators (#6398): the BPF mixer phase and the
# frequency-offset phase must be renormalized or float32 rounding shrinks them
# without bound. Socket-free DSP assertions on the vendored C directly, seeding
# the drift rather than waiting hours for it. Needs the vendored RADE tree, so
# it is declared only where aethercore carries it (RADE_V2_FOUND);
# it links aethercore for the RADE objects and Opus include paths.
if(RADE_V2_FOUND)
    add_executable(rade_phase_renorm_test tests/rade_phase_renorm_test.cpp)
    target_include_directories(rade_phase_renorm_test PRIVATE ${RADE_V2_DIR}/src)
    target_link_libraries(rade_phase_renorm_test PRIVATE aethercore Qt6::Core)
    if(NOT MSVC)
        # Opus nnet.h #warns about the baseline SSE level for any includer.
        target_compile_options(rade_phase_renorm_test PRIVATE -Wno-cpp)
    endif()
    add_test(NAME rade_phase_renorm_test COMMAND rade_phase_renorm_test)
endif()

# Filesystem-only MSIX presentation-path resolution; fixtures use a private temp directory.
add_executable(external_file_path_test
    tests/external_file_path_test.cpp src/core/ExternalFilePath.cpp)
target_include_directories(external_file_path_test PRIVATE src)
target_link_libraries(external_file_path_test PRIVATE Qt6::Core)
if(WIN32)
    target_link_libraries(external_file_path_test PRIVATE shell32 ole32 uuid)
endif()
add_test(NAME external_file_path_test COMMAND external_file_path_test)

# ── Deferred retrofits: applied after the LAST test, wherever it is declared ──
#
# Three things have to hold for every test in this file: GUI harnesses get
# aetherdesktop_support, every test gets the FFTW planner cap and the isolation
# object, and every test gets a timeout. None of them can be applied at a fixed
# line, because a line only sees what is above it. They used to be plain loops
# at this spot, new tests were appended below them, and those tests were skipped
# without any message (#6063).
#
# So the loops are one function, scheduled with cmake_language(DEFER CALL). This
# file is include()d, so the deferral scope is the ROOT directory: the call runs
# after the last line of the root CMakeLists.txt, whatever is declared below
# this point. Targets and tests are still mutable there; generation has not
# started.
#
# The set of executables is DERIVED, not listed: everything this directory has
# declared since the baseline taken at the top of this file. Not the registered
# test names: a test can be registered under a name that is not its target's
# (settings_browser_dialog, app_settings_safety_<scenario>), and a test's COMMAND
# cannot be read back at configure time. Not a `_test$` name match either:
# naming is not a reliable proxy for what a binary opens (see the planner-bound
# comment above), and some executables named *_test are registered as no test
# at all. The set therefore also holds the developer probes and analysis tools
# declared in this file (icom_live_probe, ax25_replay, ...). For those the
# isolation does nothing unless they open a WDSP channel, and then it keeps a
# probe from replacing the developer's real wisdom cache. The baseline keeps
# every production target (AetherSDR, aetherd, aethercore) out of the set.
# "Since the baseline" has to mean this file and nothing else, so the set is
# bounded from the other side as well: an executable in it that this file's
# text does not declare fails the configure step by name (see "Bound" at the
# top of this file).
#
# Opting an executable out of the isolation object is explicit and carries its
# reason. Anywhere in this file:
#
#   set_property(TARGET <executable> PROPERTY
#       AETHER_TEST_NO_WISDOM_ISOLATION "<why this binary must plan uncapped>")
#
# The value IS the reason: empty, or a bare ON/1/TRUE, fails the configure step,
# and so does setting it on a target that links the object anyway. Every opt-out
# is printed in the configure log. It is meant for a measurement tool whose
# subject is the uncapped planner; such a tool has to point
# AETHER_WDSP_WISDOM_DIR somewhere itself, or it writes the developer's real
# cache. There is no opt-out from the ctest ENVIRONMENT cap or from the TIMEOUT:
# both belong to registered tests, and no test has needed one.
#
# aether_assert_tests_retrofitted() then reads the result back and fails the
# configure step, naming each miss. It is scheduled from inside the retrofit, so
# it runs after any call that was deferred in between, and a test such a call
# registers is named as a miss rather than skipped.
#
# That the assertion ran is itself checked, because a check that never runs and
# a check that finds nothing print the same: it leaves a marker on
# aether_test_wisdom_isolation, and the file(GENERATE) below the functions
# fails the generate step when the marker is absent.

# The isolation TU, compiled once and linked into every executable declared in
# this file by aether_retrofit_tests() below. Declared here, not deferred. An
# OBJECT library rather than STATIC on purpose: its only content is a
# namespace-scope object whose CONSTRUCTOR is the entire point, and a static
# library's unreferenced object file can be dropped at link time, which would
# silently remove the protection.
add_library(aether_test_wisdom_isolation OBJECT
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/TestWdspWisdomIsolation.cpp)
target_compile_definitions(aether_test_wisdom_isolation PRIVATE
    AETHER_TEST_WISDOM_DIR="${AETHER_TEST_WISDOM_DIR}"
    AETHER_TEST_FFTW_TIMELIMIT_STR="${AETHER_TEST_FFTW_TIMELIMIT}")

# ── Default test timeout — every test gets a ceiling ────────────────────────
#
# A timeout bounds a stalled test and makes CTest emit its captured output
# under --output-on-failure (#5271).
#
# 300s is data-derived, not a guess: across the last 10 gate-lane runs and
# the 4 most recent full-suite sanitizer runs, 90% of tests average under
# ~3s, and the slowest legitimate completion ever recorded was the
# since-removed spectral_nr_test at 276.6s under the sanitizer lane (#5271 has
# the tables); nothing remaining comes close. If a test
# legitimately outgrows 300s, give IT a bigger explicit TIMEOUT below its
# add_test — never raise this default for one test's sake.
#
# The loop only fills the gap: a test that already declares its own TIMEOUT
# (vkamp_connection_test, asr_gpu_probe_test) keeps it. A CMake TIMEOUT
# property always beats a `ctest --timeout` flag, so this is authoritative
# in every lane — gate steps, sanitizers, and local dev alike. Applied by
# aether_retrofit_tests() below.
#
# ── Sanitizer builds scale every TIMEOUT ────────────────────────────────────
#
# The ceilings above, and each test's own TIMEOUT, are sized for an
# uninstrumented build; sanitizer instrumentation makes the same test several
# times slower in wall-clock time. So in an instrumented build,
# aether_retrofit_tests() multiplies every TIMEOUT (the test's own, or the
# default above) by AETHER_SANITIZER_TIMEOUT_SCALE. An ordinary build keeps
# every limit exactly as written, so a slow test still fails fast there; if one
# outgrows its limit in an ordinary build, raise ITS TIMEOUT, not the scale.
#
# "Instrumented": AETHERSDR_SANITIZER is set, or -fsanitize= appears in the
# global C/C++ flags (how sanitizers.yml builds) or in a configuration's
# CMAKE_<LANG>_FLAGS_<CONFIG>. A test TIMEOUT is not per-configuration, so a
# multi-config generator scales when ANY of its configurations is instrumented.
set(AETHER_SANITIZER_TIMEOUT_SCALE 4 CACHE STRING
    "Multiplier applied to every test TIMEOUT in a sanitizer-instrumented build")
if(NOT AETHER_SANITIZER_TIMEOUT_SCALE MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR
        "AETHER_SANITIZER_TIMEOUT_SCALE must be a positive integer, got "
        "'${AETHER_SANITIZER_TIMEOUT_SCALE}'.")
endif()
set(_aether_compile_flags "${CMAKE_C_FLAGS} ${CMAKE_CXX_FLAGS}")
if(CMAKE_CONFIGURATION_TYPES)
    set(_aether_flag_configs ${CMAKE_CONFIGURATION_TYPES})
else()
    set(_aether_flag_configs ${CMAKE_BUILD_TYPE})
endif()
foreach(_aether_flag_config IN LISTS _aether_flag_configs)
    string(TOUPPER "${_aether_flag_config}" _aether_flag_config)
    string(APPEND _aether_compile_flags
        " ${CMAKE_C_FLAGS_${_aether_flag_config}} ${CMAKE_CXX_FLAGS_${_aether_flag_config}}")
endforeach()
set(_aether_tests_instrumented OFF)
if(NOT AETHERSDR_SANITIZER STREQUAL "none"
        OR _aether_compile_flags MATCHES "-fsanitize=")
    set(_aether_tests_instrumented ON)
    message(STATUS "Sanitizer-instrumented build: test TIMEOUTs scaled x"
                   "${AETHER_SANITIZER_TIMEOUT_SCALE}")
endif()

# Every executable declared in this file: the directory's targets now, minus the
# baseline from the top of the file, each one checked against the names this
# file's text declares.
function(aether_collect_test_executables out_var)
    if(NOT _aether_targets_before_tests)
        message(FATAL_ERROR
            "tests/tests.cmake: the target baseline (_aether_targets_before_tests) "
            "is empty or unset, so the test executables cannot be told apart from "
            "production targets.")
    endif()
    if(NOT _aether_executables_declared_here)
        message(FATAL_ERROR
            "tests/tests.cmake: the list of executables this file declares "
            "(_aether_executables_declared_here) is empty or unset, so the set "
            "of test executables cannot be bounded.")
    endif()
    get_property(_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    list(REMOVE_ITEM _targets ${_aether_targets_before_tests})
    set(_executables "")
    set(_strays "")
    foreach(_target IN LISTS _targets)
        get_target_property(_type ${_target} TYPE)
        if(NOT _type STREQUAL "EXECUTABLE")
            continue()
        endif()
        if(_target IN_LIST _aether_executables_declared_here)
            list(APPEND _executables ${_target})
        else()
            list(APPEND _strays ${_target})
        endif()
    endforeach()
    if(_strays)
        list(JOIN _strays ", " _stray_text)
        message(FATAL_ERROR
            "tests/tests.cmake: executable(s) declared in the root directory after "
            "the test baseline, but not by tests/tests.cmake: ${_stray_text}\n"
            "The deferred test retrofits cannot tell such a target from a test "
            "executable and would link aether_test_wisdom_isolation into it. "
            "Declare a production target above include(tests/tests.cmake) in the "
            "root CMakeLists.txt, and a test or tool in tests/tests.cmake, with "
            "its name written out.")
    endif()
    set(${out_var} "${_executables}" PARENT_SCOPE)
endfunction()

function(aether_retrofit_tests)
    aether_collect_test_executables(_test_executables)
    foreach(_target IN LISTS _test_executables)
        get_target_property(_links ${_target} LINK_LIBRARIES)

        # GUI harnesses that link aethercore used to receive ThemeManager,
        # SettingsHelpers, and ShortcutManager accidentally from that engine
        # archive. Preserve their desktop dependency without exposing desktop
        # support to engine-only tests. Test executables only: this runs after
        # the root file's aether_assert_no_qtwidgets() checks, so it must never
        # be able to add a link to a production target.
        if(";${_links};" MATCHES ";aethercore;"
                AND ";${_links};" MATCHES ";Qt6::Widgets;"
                AND NOT ";${_links};" MATCHES ";aetherdesktop_support;")
            target_link_libraries(${_target} PRIVATE aetherdesktop_support)
        endif()

        # The linked-in initializer covers running the binary DIRECTLY, which
        # ctest properties cannot reach and which is how a test is usually
        # debugged. Once per executable, however many tests it backs. Not for
        # an executable that opted out; the assertion checks the reason it gave.
        get_property(_opted_out TARGET ${_target}
            PROPERTY AETHER_TEST_NO_WISDOM_ISOLATION SET)
        if(NOT _opted_out
                AND NOT ";${_links};" MATCHES ";aether_test_wisdom_isolation;")
            target_link_libraries(${_target} PRIVATE aether_test_wisdom_isolation)
        endif()
    endforeach()

    get_property(_tests DIRECTORY PROPERTY TESTS)
    foreach(_test IN LISTS _tests)
        # ctest ENVIRONMENT covers `ctest` runs and documents the values in
        # CTestTestfile.cmake. APPEND, so the QT_QPA_PLATFORM=offscreen entries
        # already set on the GUI-touching ones survive rather than being replaced.
        set_property(TEST ${_test} APPEND PROPERTY ENVIRONMENT
            "AETHER_WDSP_FFTW_TIMELIMIT=${AETHER_TEST_FFTW_TIMELIMIT}"
            "AETHER_WDSP_WISDOM_DIR=${AETHER_TEST_WISDOM_DIR}")

        # The default ceiling (see "Default test timeout" above). Only fills the
        # gap: a test that declares its own TIMEOUT keeps it. An explicit
        # TIMEOUT 0 is ctest's "no timeout", so it counts as a gap and is
        # replaced too: the rule is a ceiling on every test.
        get_test_property(${_test} TIMEOUT _existing_timeout)
        if(NOT _existing_timeout)
            set(_existing_timeout 300)
            set_tests_properties(${_test} PROPERTIES TIMEOUT 300)
        endif()

        # The sanitizer allowance (see "Sanitizer builds scale every TIMEOUT").
        if(_aether_tests_instrumented)
            if(NOT _existing_timeout MATCHES "^[0-9]+$")
                message(FATAL_ERROR
                    "test ${_test}: TIMEOUT '${_existing_timeout}' is not a whole "
                    "number of seconds, so it cannot be scaled for a sanitizer build.")
            endif()
            math(EXPR _scaled_timeout
                "${_existing_timeout} * ${AETHER_SANITIZER_TIMEOUT_SCALE}")
            set_tests_properties(${_test} PROPERTIES TIMEOUT ${_scaled_timeout})
        endif()
    endforeach()

    cmake_language(DEFER CALL aether_assert_tests_retrofitted)
endfunction()

# The check that makes the guarantees above true rather than stated. A miss in
# the cap, the TIMEOUT or the isolation object would otherwise pass silently:
# the suite still goes green without them. A missing aetherdesktop_support
# would not, it fails at link time, but it is read back here as well so that it
# is reported at configure time and by name. Reads the properties back from the
# tests and targets; it does not trust the loops above to have run.
function(aether_assert_tests_retrofitted)
    set(_misses "")
    get_property(_tests DIRECTORY PROPERTY TESTS)
    foreach(_test IN LISTS _tests)
        get_test_property(${_test} ENVIRONMENT _environment)
        if(NOT ";${_environment};" MATCHES ";AETHER_WDSP_FFTW_TIMELIMIT="
                OR NOT ";${_environment};" MATCHES ";AETHER_WDSP_WISDOM_DIR=")
            list(APPEND _misses "test ${_test}: no FFTW planner cap in ENVIRONMENT")
        endif()
        get_test_property(${_test} TIMEOUT _timeout)
        if(NOT _timeout)
            list(APPEND _misses "test ${_test}: no TIMEOUT")
        endif()
    endforeach()
    aether_collect_test_executables(_test_executables)
    set(_opt_outs "")
    foreach(_target IN LISTS _test_executables)
        get_target_property(_links ${_target} LINK_LIBRARIES)
        if(";${_links};" MATCHES ";aethercore;"
                AND ";${_links};" MATCHES ";Qt6::Widgets;"
                AND NOT ";${_links};" MATCHES ";aetherdesktop_support;")
            list(APPEND _misses
                "executable ${_target}: GUI harness without aetherdesktop_support")
        endif()
        set(_has_object FALSE)
        if(";${_links};" MATCHES ";aether_test_wisdom_isolation;")
            set(_has_object TRUE)
        endif()
        get_property(_opted_out TARGET ${_target}
            PROPERTY AETHER_TEST_NO_WISDOM_ISOLATION SET)
        if(NOT _opted_out)
            if(NOT _has_object)
                list(APPEND _misses
                    "executable ${_target}: aether_test_wisdom_isolation not linked")
            endif()
            continue()
        endif()
        get_property(_reason TARGET ${_target}
            PROPERTY AETHER_TEST_NO_WISDOM_ISOLATION)
        string(STRIP "${_reason}" _reason)
        string(REPLACE ";" "," _reason "${_reason}")
        string(TOUPPER "${_reason}" _reason_upper)
        if(_reason STREQUAL ""
                OR _reason_upper MATCHES "^(1|ON|YES|TRUE|Y|0|OFF|NO|FALSE|N)$")
            list(APPEND _misses
                "executable ${_target}: AETHER_TEST_NO_WISDOM_ISOLATION without a reason")
        elseif(_has_object)
            list(APPEND _misses
                "executable ${_target}: opts out, yet links aether_test_wisdom_isolation")
        else()
            list(APPEND _opt_outs "${_target}: ${_reason}")
        endif()
    endforeach()
    if(_misses)
        list(LENGTH _misses _miss_count)
        list(JOIN _misses "\n  " _miss_text)
        message(FATAL_ERROR
            "tests/tests.cmake: ${_miss_count} test retrofit(s) missing:\n"
            "  ${_miss_text}\n"
            "Every registered test needs the FFTW planner cap and a TIMEOUT. Every "
            "executable declared in tests/tests.cmake links "
            "aether_test_wisdom_isolation unless it sets "
            "AETHER_TEST_NO_WISDOM_ISOLATION to its reason, and links "
            "aetherdesktop_support if it is a GUI harness (aethercore and "
            "Qt6::Widgets). "
            "aether_retrofit_tests() applies all of it; see the comment above it.")
    endif()

    # Said once per configure, so that an opt-out is never silent and a log
    # shows what was checked.
    foreach(_opt_out IN LISTS _opt_outs)
        message(STATUS "tests/tests.cmake: no wisdom isolation in ${_opt_out}")
    endforeach()
    list(LENGTH _tests _test_count)
    list(LENGTH _test_executables _executable_count)
    list(LENGTH _opt_outs _opt_out_count)
    if(AETHER_TEST_FFTW_TIMELIMIT STREQUAL "")
        set(_cap "FFTW planner UNBOUNDED (AETHER_TEST_FFTW_TIMELIMIT is empty)")
    else()
        set(_cap "FFTW planner cap ${AETHER_TEST_FFTW_TIMELIMIT} s")
    endif()
    string(CONCAT _summary
        "${_test_count} tests and ${_executable_count} executables checked / "
        "${_opt_out_count} opted out of the wisdom isolation / ${_cap}")
    message(STATUS "tests/tests.cmake: ${_summary}")

    # The marker the file(GENERATE) below looks for. Last statement on purpose:
    # it is set only when everything above ran to the end.
    set_property(TARGET aether_test_wisdom_isolation
        PROPERTY AETHER_TESTS_RETROFIT_ASSERTED "${_summary}")
endfunction()

# A light shared object (see "Shared app-source objects") in a test that links
# aethercore, or aetherdesktop_support (which links aethercore and compiles some
# of the same sources), would be a second copy of engine code next to it.
# Deferred so it sees every test, including those declared below.
function(aether_assert_light_objects_stay_light)
    aether_collect_test_executables(_targets)
    foreach(_t IN LISTS _targets)
        get_target_property(_srcs ${_t} SOURCES)
        get_target_property(_links ${_t} LINK_LIBRARIES)
        if(NOT ";${_links};" MATCHES ";(aethercore|aetherdesktop_support);")
            continue()
        endif()
        foreach(_obj IN LISTS _aether_test_light_objects)
            if("${_srcs}" MATCHES "TARGET_OBJECTS:${_obj}>")
                message(FATAL_ERROR
                    "tests/tests.cmake: ${_t} links aethercore or aetherdesktop_support "
                    "and takes ${_obj}, a light object holding engine code those "
                    "libraries already contain. Drop the object from that test.")
            endif()
        endforeach()
    endforeach()
endfunction()
cmake_language(DEFER CALL aether_assert_light_objects_stay_light)

cmake_language(DEFER CALL aether_retrofit_tests)

# The check on the check. Generator expressions are evaluated after every
# deferred call has run, so this is where "the assertion never ran" becomes an
# error: without the marker the expression asks for a target that does not
# exist, and the generate step fails naming it. With the marker it writes the
# assertion's summary line to the build directory.
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/tests-retrofit-gate.txt" CONTENT
    "$<TARGET_PROPERTY:$<IF:$<BOOL:$<TARGET_PROPERTY:aether_test_wisdom_isolation,AETHER_TESTS_RETROFIT_ASSERTED>>,aether_test_wisdom_isolation,AETHER_TESTS_RETROFIT_ASSERTION_DID_NOT_RUN>,AETHER_TESTS_RETROFIT_ASSERTED>\n")

# Socket-free capability/extension tests: injected transport, no QLocalServer
# and no radio connect. Exercises the same dispatcher used by the bridge.
add_executable(droop_calibration_seam_test tests/droop_calibration_seam_test.cpp)
target_include_directories(droop_calibration_seam_test PRIVATE src tests)
target_link_libraries(droop_calibration_seam_test PRIVATE aetherdesktop_support Qt6::Core)
add_test(NAME droop_calibration_seam_test COMMAND droop_calibration_seam_test)


# Public metadata and geodesic math only; no sockets.
add_executable(radar_coverage_test tests/radar_coverage_test.cpp ${RADAR_TEST_RESOURCES})
target_include_directories(radar_coverage_test PRIVATE src)
target_link_libraries(radar_coverage_test PRIVATE Qt6::Core)
add_test(NAME radar_coverage_test COMMAND radar_coverage_test)

# Bounded native COG reader; optional positional local TIFF enables live-sample proof.
add_executable(opera_radar_image_test tests/opera_radar_image_test.cpp)
target_include_directories(opera_radar_image_test PRIVATE src)
target_link_libraries(opera_radar_image_test PRIVATE aethercore Qt6::Core Qt6::Gui)
add_test(NAME opera_radar_image_test COMMAND opera_radar_image_test)

add_executable(regional_radar_source_test tests/regional_radar_source_test.cpp src/gui/map/WeatherRadarSource.cpp)
target_include_directories(regional_radar_source_test PRIVATE src)
target_link_libraries(regional_radar_source_test PRIVATE Qt6::Core)
add_test(NAME regional_radar_source_test COMMAND regional_radar_source_test)

set_tests_properties(radar_coverage_test opera_radar_image_test regional_radar_source_test PROPERTIES TIMEOUT 30)

# Production tile adapter and primary/fallback controller; injected replies, no sockets.
add_executable(libre_radar_test tests/libre_radar_test.cpp
    src/gui/map/LibreRadarNetwork.cpp src/gui/map/RegionalRadarComposite.cpp
    src/gui/map/WeatherRadarSource.cpp src/gui/map/MapProviderNetworkAccessManager.cpp $<TARGET_OBJECTS:aether_test_network_diagnostics>)
target_include_directories(libre_radar_test PRIVATE src)
target_link_libraries(libre_radar_test PRIVATE Qt6::Core Qt6::Gui Qt6::Network Qt6::Concurrent Qt6::Test)
add_test(NAME libre_radar_test COMMAND libre_radar_test)
set_tests_properties(libre_radar_test PROPERTIES TIMEOUT 30)

# Network-byte decoder corpus; generated bounded fixtures, no sockets.
add_executable(opera_radar_corpus_test tests/opera_radar_corpus_test.cpp)
target_include_directories(opera_radar_corpus_test PRIVATE src tests)
target_link_libraries(opera_radar_corpus_test PRIVATE aethercore Qt6::Core Qt6::Gui)
add_test(NAME opera_radar_corpus_test COMMAND opera_radar_corpus_test)
set_tests_properties(opera_radar_corpus_test PROPERTIES TIMEOUT 30)

# Model-free algorithms and injected HTTP replies: no sockets, weights or ORT.
add_executable(deepfist_committer_test tests/deepfist_committer_test.cpp)
target_include_directories(deepfist_committer_test PRIVATE src)
target_link_libraries(deepfist_committer_test PRIVATE Qt6::Core)
add_test(NAME deepfist_committer_test COMMAND deepfist_committer_test)
set_tests_properties(deepfist_committer_test PROPERTIES TIMEOUT 20)
add_executable(deepcw_ctc_test tests/deepcw_ctc_test.cpp src/core/DeepCwEngine.cpp src/core/DeepCwCommitter.cpp)
target_include_directories(deepcw_ctc_test PRIVATE src)
add_test(NAME deepcw_ctc_test COMMAND deepcw_ctc_test)
set_tests_properties(deepcw_ctc_test PROPERTIES TIMEOUT 20)
add_executable(deepfist_model_assets_test
    tests/deepfist_model_assets_test.cpp
    src/core/CwModelAssets.cpp src/core/CwModelAssets.h src/core/NetworkDiagnostics.cpp)
target_include_directories(deepfist_model_assets_test PRIVATE src tests)
target_compile_definitions(deepfist_model_assets_test PRIVATE DEEPFIST_MODEL_BASE_URL="")
target_link_libraries(deepfist_model_assets_test PRIVATE Qt6::Core Qt6::Network Qt6::Concurrent)
add_test(NAME deepfist_model_assets_test COMMAND deepfist_model_assets_test)
set_tests_properties(deepfist_model_assets_test PROPERTIES TIMEOUT 20)

# Real backends (built with ONNX Runtime): file/PCM tests only; no sockets or sound devices.
if(ORT_FOUND)
    add_executable(deepfist_cw_model_test tests/deepfist_cw_model_test.cpp)
    target_include_directories(deepfist_cw_model_test PRIVATE src third_party/deepfist)
    target_link_libraries(deepfist_cw_model_test PRIVATE aethercore Qt6::Core)
    add_test(NAME deepfist_cw_model_test COMMAND deepfist_cw_model_test)
    add_test(NAME deepfist_carrier_regression_test COMMAND deepfist_cw_model_test --carrier)
    add_test(NAME deepfist_cw_churn_test COMMAND deepfist_cw_model_test --churn)
    add_test(NAME deepfist_weak_signal_test COMMAND deepfist_cw_model_test --weak)
    set_tests_properties(deepfist_cw_churn_test deepfist_carrier_regression_test deepfist_weak_signal_test PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 120)
    add_test(NAME deepfist_cw_model_inference_test COMMAND deepfist_cw_model_test --infer)
    add_test(NAME deepfist_cw_model_download_inference_test COMMAND deepfist_cw_model_test --download-infer)
    set_tests_properties(deepfist_cw_model_test PROPERTIES TIMEOUT 15)
    set_tests_properties(deepfist_cw_model_inference_test deepfist_cw_model_download_inference_test PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 60)
    add_executable(deepcw_rx_backend_test tests/deepcw_rx_backend_test.cpp)
    target_include_directories(deepcw_rx_backend_test PRIVATE src tests)
    target_link_libraries(deepcw_rx_backend_test PRIVATE aethercore Qt6::Core Qt6::Network)
    add_test(NAME deepcw_rx_backend_test COMMAND deepcw_rx_backend_test)
    set_tests_properties(deepcw_rx_backend_test PROPERTIES TIMEOUT 20)
    add_executable(deep_rtty_rx_backend_test tests/deep_rtty_rx_backend_test.cpp)
    target_include_directories(deep_rtty_rx_backend_test PRIVATE src tests)
    target_link_libraries(deep_rtty_rx_backend_test PRIVATE aethercore Qt6::Core Qt6::Network)
    add_test(NAME deep_rtty_rx_backend_test COMMAND deep_rtty_rx_backend_test)
    set_tests_properties(deep_rtty_rx_backend_test PROPERTIES TIMEOUT 20)
    # The demo cases through DeepRTTY, with a model already on this computer (never downloaded here).
    add_test(NAME rtty_decoder_pcm_deeprtty_test COMMAND rtty_decoder_pcm_test deeprtty)
    set_tests_properties(rtty_decoder_pcm_deeprtty_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
endif()


# Socket-free production RX facade: selection and lifecycle without model downloads.
add_executable(cw_rx_model_test tests/cw_rx_model_test.cpp)
target_include_directories(cw_rx_model_test PRIVATE src)
target_link_libraries(cw_rx_model_test PRIVATE aethercore Qt6::Core)
add_test(NAME cw_rx_model_test COMMAND cw_rx_model_test)
set_tests_properties(cw_rx_model_test PROPERTIES TIMEOUT 15)

# SleepInhibitor Linux backend order (#6192): GNOME/KDE suspend-only inhibit
# before logind's sleep block; never a screensaver inhibit. No D-Bus calls.
add_executable(sleep_inhibitor_backend_test
    tests/sleep_inhibitor_backend_test.cpp
    src/core/SleepInhibitor.cpp
)
target_include_directories(sleep_inhibitor_backend_test PRIVATE src)
target_link_libraries(sleep_inhibitor_backend_test PRIVATE Qt6::Core)
if(Qt6DBus_FOUND)
    target_compile_definitions(sleep_inhibitor_backend_test PRIVATE HAVE_DBUS)
    target_link_libraries(sleep_inhibitor_backend_test PRIVATE Qt6::DBus)
endif()
if(APPLE)
    target_link_libraries(sleep_inhibitor_backend_test PRIVATE "-framework IOKit" "-framework CoreFoundation")
endif()
add_test(NAME sleep_inhibitor_backend_test COMMAND sleep_inhibitor_backend_test)

# Connected-radio LatencyCritical hold: idempotent set(), release on disconnect
# and destruction, retry after a failed begin; on macOS the real activity.
add_executable(latency_critical_hold_test tests/latency_critical_hold_test.cpp)
target_include_directories(latency_critical_hold_test PRIVATE src)
target_link_libraries(latency_critical_hold_test PRIVATE aethercore Qt6::Core)
add_test(NAME latency_critical_hold_test COMMAND latency_critical_hold_test)
set_tests_properties(latency_critical_hold_test PROPERTIES TIMEOUT 15)

# Anonymous-pipe output injection: no sockets, audio devices or helper processes.
if(HAVE_PIPEWIRE)
    add_executable(pipewire_rx_bridge_test tests/pipewire_rx_bridge_test.cpp)
    target_include_directories(pipewire_rx_bridge_test PRIVATE src)
    target_link_libraries(pipewire_rx_bridge_test PRIVATE aethercore Qt6::Core)
    add_test(NAME pipewire_rx_bridge_test COMMAND pipewire_rx_bridge_test)
endif()

# Socket-free receive buffering: lifecycle, metadata, overload and worker delivery.
add_executable(flex_receive_data_test tests/flex_receive_data_test.cpp
    src/core/backends/flex/FlexReceiveData.cpp)
target_include_directories(flex_receive_data_test PRIVATE src)
target_link_libraries(flex_receive_data_test PRIVATE Qt6::Core)
add_test(NAME flex_receive_data_test COMMAND flex_receive_data_test)
# Socket-free production LAN/WAN ingress and typed slice ownership lifecycle.
add_executable(flex_slice_observation_test tests/flex_slice_observation_test.cpp)
target_include_directories(flex_slice_observation_test PRIVATE src tests)
target_link_libraries(flex_slice_observation_test PRIVATE aethercore Qt6::Core Qt6::Test)
set_target_properties(flex_slice_observation_test PROPERTIES AUTOMOC ON)
add_test(NAME flex_slice_observation_test COMMAND flex_slice_observation_test)
# Path forecast engine against the Python reference; damaged weights are refused.
# Fixtures: tools/path_forecast/make_test_fixture.py.
add_executable(path_forecast_model_test
    tests/path_forecast_model_test.cpp
    src/core/PathForecast.cpp
    src/core/PathForecastModel.cpp
)
target_include_directories(path_forecast_model_test PRIVATE src)
target_link_libraries(path_forecast_model_test PRIVATE Qt6::Core Qt6::Test)
target_compile_definitions(path_forecast_model_test PRIVATE
    PATH_FORECAST_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/path_forecast")
set_target_properties(path_forecast_model_test PROPERTIES AUTOMOC ON)
add_test(NAME path_forecast_model_test COMMAND path_forecast_model_test)

# Own-report history: bounds, bad input, restart, damaged and newer files, and
# what it hands to the forecast.
add_executable(path_report_store_test
    tests/path_report_store_test.cpp
    src/core/PathReportStore.cpp
    src/core/SettingsDatabase.cpp
    src/core/SettingsPaths.cpp
)
target_include_directories(path_report_store_test PRIVATE src tests)
target_link_libraries(path_report_store_test PRIVATE aether_sqlite3 Qt6::Core Qt6::Test)
set_target_properties(path_report_store_test PROPERTIES AUTOMOC ON)
add_test(NAME path_report_store_test COMMAND path_report_store_test)

# The opt-in collector: off by default, own signal only, choice persisted.
add_executable(path_report_collector_test tests/path_report_collector_test.cpp)
target_include_directories(path_report_collector_test PRIVATE src tests)
target_link_libraries(path_report_collector_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME path_report_collector_test COMMAND path_report_collector_test)

# The forecast container on the radio copies three rules of the app, without Qt.
# The same input must give the same history and solar values (NO sockets).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(path_forecast_agent_test
        tests/path_forecast_agent_test.cpp
        tools/path-forecast-agent/forecast.cpp
        tools/path-forecast-agent/history.cpp
    )
    target_include_directories(path_forecast_agent_test PRIVATE src)
    target_link_libraries(path_forecast_agent_test PRIVATE aethercore Qt6::Core Qt6::Test)
    add_test(NAME path_forecast_agent_test COMMAND path_forecast_agent_test)
endif()

# The history file's own thread: order, saving at the end, damaged files (NO sockets).
add_executable(path_report_history_test tests/path_report_history_test.cpp)
target_include_directories(path_report_history_test PRIVATE src)
target_link_libraries(path_report_history_test PRIVATE aethercore Qt6::Core Qt6::Test)
add_test(NAME path_report_history_test COMMAND path_report_history_test)

# What the map's forecast layer says and shows: words, solar fallback, places,
# the weights file, shared settings, heat placement, and the table by keyboard.
add_executable(path_forecast_view_test
    tests/path_forecast_view_test.cpp
    src/gui/PathForecastTable.cpp
    src/gui/map/PathForecastHeat.cpp)
target_include_directories(path_forecast_view_test PRIVATE src src/gui tests)
target_link_libraries(path_forecast_view_test PRIVATE aethercore Qt6::Core Qt6::Gui
    Qt6::Widgets Qt6::Concurrent Qt6::Test)
add_test(NAME path_forecast_view_test COMMAND path_forecast_view_test)

# M4 waveform/file-transfer admission, wire encoding and staged export validation.
add_executable(file_transfer_control_test tests/file_transfer_control_test.cpp)
target_include_directories(file_transfer_control_test PRIVATE src tests)
target_link_libraries(file_transfer_control_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME file_transfer_control_test COMMAND file_transfer_control_test)
add_executable(profile_export_validation_test tests/profile_export_validation_test.cpp)
target_include_directories(profile_export_validation_test PRIVATE src)
target_link_libraries(profile_export_validation_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME profile_export_validation_test COMMAND profile_export_validation_test)

# Inert transport and synchronous callback injection; no sockets are opened.
add_executable(transfer_lifecycle_test tests/transfer_lifecycle_test.cpp)
target_include_directories(transfer_lifecycle_test PRIVATE src)
target_link_libraries(transfer_lifecycle_test PRIVATE aethercore Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME transfer_lifecycle_test COMMAND transfer_lifecycle_test)

# The update and firmware HTTP transport retries a connection reset before
# receiving bytes, but never repeats a partial, rejected or oversized transfer.
# Binds an ephemeral 127.0.0.1 TCP listener to serve versioned HTTP/1.1 replies.
add_executable(capped_download_test
    tests/capped_download_test.cpp
    src/core/CappedDownload.cpp
)
target_include_directories(capped_download_test PRIVATE src)
target_link_libraries(capped_download_test PRIVATE Qt6::Core Qt6::Network Qt6::Test)
set_target_properties(capped_download_test PROPERTIES AUTOMOC ON)
add_test(NAME capped_download_test COMMAND capped_download_test)
set_tests_properties(capped_download_test PROPERTIES TIMEOUT 30)

# Which failures the update and firmware transport retries before a body
# arrives, including the HTTP/2 refusals a loopback peer cannot produce.
# Socket-free.
add_executable(capped_download_retry_policy_test
    tests/capped_download_retry_policy_test.cpp
    src/core/CappedDownload.cpp
)
target_include_directories(capped_download_retry_policy_test PRIVATE src)
target_link_libraries(capped_download_retry_policy_test PRIVATE Qt6::Core Qt6::Network Qt6::Test)
set_target_properties(capped_download_retry_policy_test PROPERTIES AUTOMOC ON)
add_test(NAME capped_download_retry_policy_test COMMAND capped_download_retry_policy_test)
