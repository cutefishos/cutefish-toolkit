find_package(GTest REQUIRED)
include(GoogleTest)

# Linked against the base library alone, which proves it needs no display.
add_executable(cutefish-toolkit-base-tests
    base/appimage_test.cpp
    base/application_bundle_test.cpp
    base/collator_test.cpp
    base/dbus_test.cpp
    base/desktop_entry_test.cpp
    base/event_loop_test.cpp
    base/file_test.cpp
    base/hash_test.cpp
    base/helpers_test.cpp
    base/i18n_test.cpp
    base/io_helpers_test.cpp
    base/geometry_test.cpp
    base/json_test.cpp
    base/locale_test.cpp
    base/logging_test.cpp
    base/mime_test.cpp
    base/process_test.cpp
    base/property_list_test.cpp
    base/region_test.cpp
    base/settings_test.cpp
    base/signal_test.cpp
    base/strings_test.cpp
    base/thread_pool_test.cpp
    base/timer_test.cpp
    base/transform_test.cpp
    base/user_directory_test.cpp
)

target_link_libraries(cutefish-toolkit-base-tests PRIVATE cutefish-toolkit-base GTest::gtest_main)

gtest_discover_tests(cutefish-toolkit-base-tests PROPERTIES FIXTURES_REQUIRED isolation)

add_executable(cutefish-toolkit-tests
    main.cpp
    about_dialog_test.cpp
    animation_test.cpp
    bitmap_test.cpp
    canvas_2d_test.cpp
    bubble_shape_test.cpp
    clipboard_test.cpp
    color_profile_test.cpp
    color_test.cpp
    controls_test.cpp
    drop_down_popup_test.cpp
    fast_blur_test.cpp
    file_drop_area_test.cpp
    font_file_test.cpp
    frame_cost_test.cpp
    header_backdrop_test.cpp
    glyph_run_test.cpp
    image_formats_test.cpp
    image_info_test.cpp
    image_view_test.cpp
    input_test.cpp
    label_test.cpp
    language_change_test.cpp
    layout_cost_test.cpp
    layout_test.cpp
    line_breaks_test.cpp
    menu_test.cpp
    painter_test.cpp
    pixel_test.cpp
    cell_layout_test.cpp
    round_image_button_test.cpp
    scroll_test.cpp
    shell_protocol_test.cpp
    test_driver_test.cpp
    text_area_test.cpp
    text_cost_test.cpp
    text_field_test.cpp
    text_layout_test.cpp
    text_metrics_test.cpp
    touch_test.cpp
    window_test.cpp
    window_tab_bar_test.cpp
    window_hints_test.cpp
    window_restore_test.cpp
    zoomable_image_view_test.cpp
    compositing_test.cpp
    backdrop_test.cpp
    test_views.h
)

configure_file(data/fonts.conf.in ${CMAKE_CURRENT_BINARY_DIR}/fonts.conf @ONLY)

# The image tests write their files with the codecs' own encoders.
pkg_check_modules(ImageTestEncoders REQUIRED IMPORTED_TARGET libjpeg libpng libwebp libtiff-4 libjxl zlib)
target_link_libraries(cutefish-toolkit-tests PRIVATE cutefish-toolkit GTest::gtest PkgConfig::ImageTestEncoders)
target_compile_definitions(cutefish-toolkit-tests
    PRIVATE CUTEFISH_TOOLKIT_PROTOCOL_DIR="${PROJECT_SOURCE_DIR}/protocols"
    CUTEFISH_TOOLKIT_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data"
    CUTEFISH_TOOLKIT_TEST_FONTS_CONF="${CMAKE_CURRENT_BINARY_DIR}/fonts.conf")

gtest_discover_tests(cutefish-toolkit-tests PROPERTIES FIXTURES_REQUIRED isolation)
# Read after the discovered tests, which it needs to exist.
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES ${CMAKE_CURRENT_SOURCE_DIR}/serial_tests.cmake)

# One Application per process: the embedded platform gets its own binary.
add_executable(cutefish-toolkit-embedded-tests
    embedded/main.cpp
    embedded/embedded_window_test.cpp
    embedded/embedded_controls_test.cpp
    embedded/embedded_gpu_test.cpp
    embedded/embedded_host_test.cpp
)

target_link_libraries(cutefish-toolkit-embedded-tests PRIVATE cutefish-toolkit GTest::gtest PkgConfig::Xkbcommon
    PkgConfig::Egl PkgConfig::GlesV2)
target_compile_definitions(cutefish-toolkit-embedded-tests
    PRIVATE CUTEFISH_TOOLKIT_TEST_FONTS_CONF="${CMAKE_CURRENT_BINARY_DIR}/fonts.conf")

gtest_discover_tests(cutefish-toolkit-embedded-tests PROPERTIES FIXTURES_REQUIRED isolation)

# The GL interface Skia gets, read with a Skia of the test's own.
add_executable(cutefish-toolkit-gl-interface-tests gpu/gl_interface_test.cpp)
target_link_libraries(cutefish-toolkit-gl-interface-tests PRIVATE cutefish-toolkit skia GTest::gtest GTest::gtest_main)
gtest_discover_tests(cutefish-toolkit-gl-interface-tests PROPERTIES FIXTURES_REQUIRED isolation)

# The driver reads its version limit once per process, so this one is alone.
add_executable(cutefish-toolkit-gles2-tests gpu/gles2_context_test.cpp)
target_link_libraries(cutefish-toolkit-gles2-tests PRIVATE cutefish-toolkit skia GTest::gtest GTest::gtest_main)
gtest_discover_tests(cutefish-toolkit-gles2-tests PROPERTIES FIXTURES_REQUIRED isolation)

# The font manager, called with a Skia of the test's own, and a font
# configuration of its own process.
add_executable(cutefish-toolkit-font-fallback-tests text/font_fallback_test.cpp)
target_link_libraries(cutefish-toolkit-font-fallback-tests PRIVATE cutefish-toolkit skia PkgConfig::Fontconfig
    GTest::gtest GTest::gtest_main)
target_compile_definitions(cutefish-toolkit-font-fallback-tests
    PRIVATE CUTEFISH_TOOLKIT_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
gtest_discover_tests(cutefish-toolkit-font-fallback-tests PROPERTIES FIXTURES_REQUIRED isolation)

# A headless application on the test's session bus, in a process of its own.
add_executable(cutefish-toolkit-headless-bus-tests headless_bus/headless_bus_test.cpp)
target_link_libraries(cutefish-toolkit-headless-bus-tests PRIVATE cutefish-toolkit GTest::gtest)
gtest_discover_tests(cutefish-toolkit-headless-bus-tests PROPERTIES FIXTURES_REQUIRED isolation)

# A connection against a minimal compositor in the test, on libwayland-server.
pkg_check_modules(WaylandServer REQUIRED IMPORTED_TARGET wayland-server)
set(TEST_PROTOCOL_DIR ${CMAKE_CURRENT_BINARY_DIR}/wayland-protocols)
file(MAKE_DIRECTORY ${TEST_PROTOCOL_DIR})
set(TEST_PROTOCOL_SOURCES)
foreach(xml
        stable/xdg-shell/xdg-shell.xml
        stable/viewporter/viewporter.xml
        staging/fractional-scale/fractional-scale-v1.xml
        unstable/pointer-gestures/pointer-gestures-unstable-v1.xml
        unstable/text-input/text-input-unstable-v3.xml
        unstable/xdg-output/xdg-output-unstable-v1.xml)
    get_filename_component(name ${xml} NAME_WE)
    set(code ${TEST_PROTOCOL_DIR}/${name}-protocol.c)
    set(header ${TEST_PROTOCOL_DIR}/${name}-server-protocol.h)
    add_custom_command(OUTPUT ${code}
        COMMAND ${WAYLAND_SCANNER} private-code ${WAYLAND_PROTOCOLS_DATADIR}/${xml} ${code}
        DEPENDS ${WAYLAND_PROTOCOLS_DATADIR}/${xml} VERBATIM)
    add_custom_command(OUTPUT ${header}
        COMMAND ${WAYLAND_SCANNER} server-header ${WAYLAND_PROTOCOLS_DATADIR}/${xml} ${header}
        DEPENDS ${WAYLAND_PROTOCOLS_DATADIR}/${xml} VERBATIM)
    list(APPEND TEST_PROTOCOL_SOURCES ${code} ${header})
endforeach()
# The project's own protocols, for a compositor that records their requests.
foreach(name cutefish-window-hints-v1 cutefish-window-placement-v1 cutefish-status-item-v1
        cutefish-main-menu-v1 cutefish-surface-blur-v1)
    set(code ${TEST_PROTOCOL_DIR}/${name}-protocol.c)
    set(header ${TEST_PROTOCOL_DIR}/${name}-server-protocol.h)
    set(xml ${PROJECT_SOURCE_DIR}/protocols/${name}.xml)
    add_custom_command(OUTPUT ${code}
        COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${code}
        DEPENDS ${xml} VERBATIM)
    add_custom_command(OUTPUT ${header}
        COMMAND ${WAYLAND_SCANNER} server-header ${xml} ${header}
        DEPENDS ${xml} VERBATIM)
    list(APPEND TEST_PROTOCOL_SOURCES ${code} ${header})
endforeach()

add_executable(cutefish-toolkit-wayland-tests
    wayland/connection_test.cpp
    wayland/data_device_test.cpp
    wayland/main_menu_test.cpp
    wayland/output_test.cpp
    wayland/seat_test.cpp
    wayland/selection_test.cpp
    wayland/status_item_test.cpp
    wayland/window_hints_test.cpp
    ${TEST_PROTOCOL_SOURCES}
)
target_include_directories(cutefish-toolkit-wayland-tests PRIVATE ${TEST_PROTOCOL_DIR})
target_link_libraries(cutefish-toolkit-wayland-tests PRIVATE cutefish-toolkit GTest::gtest_main
    PkgConfig::WaylandServer PkgConfig::WaylandClient PkgConfig::Xkbcommon Threads::Threads)

gtest_discover_tests(cutefish-toolkit-wayland-tests PROPERTIES FIXTURES_REQUIRED isolation)

# The last test fails when a test left a process behind or ran outside the
# launcher; ctest runs it after every other test, also when only some are
# chosen.
add_test(NAME isolation-start COMMAND ${CUTEFISH_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/isolate.py
    --start ${CUTEFISH_TEST_RECORD})
add_test(NAME isolation-check
    COMMAND ${CUTEFISH_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/isolate.py --check ${CUTEFISH_TEST_RECORD}/writes.log
        --since ${CUTEFISH_TEST_RECORD}/since --ctest ${CMAKE_CTEST_COMMAND} ${CMAKE_BINARY_DIR})
set_tests_properties(isolation-start PROPERTIES FIXTURES_SETUP isolation)
set_tests_properties(isolation-check PROPERTIES FIXTURES_CLEANUP isolation)
