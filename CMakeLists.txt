cmake_minimum_required(VERSION 3.21)
project(kaworu VERSION 1.0.0 DESCRIPTION "Kaworu: RAM stability tester for Linux (CLI + Qt6 GUI)" LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
option(KAWORU_BUILD_GUI "Build the Qt6 GUI (kaworu-gui)" ON)
option(KAWORU_WERROR "Treat warnings as errors" OFF)
set(KAWORU_SANITIZE "" CACHE STRING "Sanitizers for a test build, e.g. address,undefined or thread")
include(GNUInstallDirs)
find_package(Threads REQUIRED)

add_compile_options(-Wall -Wextra -Wpedantic)
if(KAWORU_WERROR)
    add_compile_options(-Werror)
endif()
if(KAWORU_SANITIZE)
    add_compile_options(-fsanitize=${KAWORU_SANITIZE} -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=${KAWORU_SANITIZE})
endif()

# ---- shared engine: no Qt, used by both front ends and the tests
add_library(kaworu_core STATIC core/sysinfo.cpp core/pages.cpp core/engine.cpp core/settings.cpp core/options.cpp)
target_include_directories(kaworu_core PUBLIC core)
target_link_libraries(kaworu_core PUBLIC Threads::Threads)
target_compile_definitions(kaworu_core PUBLIC KAWORU_VERSION="${PROJECT_VERSION}")
set_target_properties(kaworu_core PROPERTIES OUTPUT_NAME kaworu_core)

add_executable(kaworu-cli cli/main.cpp)
target_link_libraries(kaworu-cli PRIVATE kaworu_core)
install(TARGETS kaworu-cli)

if(KAWORU_BUILD_GUI)
    find_package(Qt6 6.4 COMPONENTS Widgets)
    if(Qt6_FOUND)
        qt_standard_project_setup()
        qt_add_executable(kaworu-gui gui/main.cpp gui/mainwindow.cpp gui/mainwindow.h gui/widgets.cpp gui/widgets.h)
        target_link_libraries(kaworu-gui PRIVATE kaworu_core Qt6::Widgets)
        install(TARGETS kaworu-gui)
        install(FILES gui/kaworu-gui.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    else()
        message(WARNING "Qt6 Widgets not found: building kaworu-cli only")
    endif()
endif()

# Lets the binaries lock test memory without root. Redo after every rebuild.
add_custom_target(cap COMMAND sudo setcap cap_ipc_lock+ep $<TARGET_FILE:kaworu-cli>
                  COMMENT "Allowing kaworu-cli to lock memory without root")

# ---- tests
enable_testing()
add_executable(kaworu_tests tests/tests.cpp)
target_link_libraries(kaworu_tests PRIVATE kaworu_core)
foreach(t pattern rng_modes cli_args page_parse page_iteration engine_clean engine_errors tail_block error_limit cache_modes
          history settings meminfo dmi topology duration_stop stop_and_restart)
    add_test(NAME ${t} COMMAND kaworu_tests ${t})
    set_tests_properties(${t} PROPERTIES ENVIRONMENT "XDG_CONFIG_HOME=${CMAKE_BINARY_DIR}/test-home/config;XDG_STATE_HOME=${CMAKE_BINARY_DIR}/test-home/state;XDG_RUNTIME_DIR=${CMAKE_BINARY_DIR}/test-home" RESOURCE_LOCK engine)
endforeach()
add_test(NAME cli_smoke COMMAND ${CMAKE_COMMAND} -DCLI=$<TARGET_FILE:kaworu-cli> -P ${CMAKE_SOURCE_DIR}/tests/cli_smoke.cmake)
set_tests_properties(cli_smoke PROPERTIES ENVIRONMENT "XDG_CONFIG_HOME=${CMAKE_BINARY_DIR}/test-home/config;XDG_STATE_HOME=${CMAKE_BINARY_DIR}/test-home/state;XDG_RUNTIME_DIR=${CMAKE_BINARY_DIR}/test-home" RESOURCE_LOCK engine)
if(TARGET kaworu-gui)
    # a real X server (xvfb) when there is one, else Qt's offscreen plugin
    find_program(XVFB_RUN xvfb-run)
    if(XVFB_RUN)
        add_test(NAME gui_selftest COMMAND ${XVFB_RUN} -a -s "-screen 0 1600x1000x24" $<TARGET_FILE:kaworu-gui> --selftest ${CMAKE_BINARY_DIR}/gui-selftest.png)
        set(KAWORU_QPA "QT_QPA_PLATFORM=xcb")
    else()
        add_test(NAME gui_selftest COMMAND kaworu-gui --selftest ${CMAKE_BINARY_DIR}/gui-selftest.png)
        set(KAWORU_QPA "QT_QPA_PLATFORM=offscreen")
    endif()
    set_tests_properties(gui_selftest PROPERTIES TIMEOUT 120 RESOURCE_LOCK engine ENVIRONMENT
        "${KAWORU_QPA};XDG_CONFIG_HOME=${CMAKE_BINARY_DIR}/test-home/config;XDG_STATE_HOME=${CMAKE_BINARY_DIR}/test-home/state;XDG_RUNTIME_DIR=${CMAKE_BINARY_DIR}/test-home")
    add_test(NAME gui_selftest_offscreen COMMAND kaworu-gui --selftest)
    set_tests_properties(gui_selftest_offscreen PROPERTIES TIMEOUT 120 RESOURCE_LOCK engine ENVIRONMENT
        "QT_QPA_PLATFORM=offscreen;XDG_CONFIG_HOME=${CMAKE_BINARY_DIR}/test-home/config;XDG_STATE_HOME=${CMAKE_BINARY_DIR}/test-home/state;XDG_RUNTIME_DIR=${CMAKE_BINARY_DIR}/test-home")
endif()
