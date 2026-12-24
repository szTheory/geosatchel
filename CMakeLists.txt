cmake_minimum_required(VERSION 3.20)

# version.txt is the only authored version. Read and validate it before
# project() so PROJECT_VERSION is always derived, never hand-edited.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/version.txt" GS_VERSION_LINES)
list(LENGTH GS_VERSION_LINES GS_VERSION_LINE_COUNT)
if(NOT GS_VERSION_LINE_COUNT EQUAL 1)
    message(FATAL_ERROR "version.txt must contain exactly one MAJOR.MINOR.PATCH line")
endif()
list(GET GS_VERSION_LINES 0 GS_VERSION)
string(STRIP "${GS_VERSION}" GS_VERSION)
if(NOT GS_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
    message(FATAL_ERROR "version.txt must be MAJOR.MINOR.PATCH, got '${GS_VERSION}'")
endif()
project(geosatchel VERSION "${GS_VERSION}" LANGUAGES C)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/version.txt")
# The libretro .info is generated unconditionally so install, test and package
# consumers always read the same derived display_version.
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/adapters/libretro")
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/adapters/libretro/geosatchel_libretro.info.in"
    "${CMAKE_CURRENT_BINARY_DIR}/adapters/libretro/geosatchel_libretro.info"
    @ONLY)

include(CTest)
include(GNUInstallDirs)
# The packaging target and the Python test suite both need the interpreter, so
# resolve it once here even when BUILD_TESTING is off.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
option(GS_TEST_VBLANK_MUTATION "Deliberately delay vblank by one tick" OFF)
option(GS_TEST_RESET_MUTATION "Deliberately restore the launch-time console on reset" OFF)
option(GS_TEST_POWER_ON_MUTATION "Deliberately keep a pending power-on request during power-off" OFF)
option(GS_BUILD_LIBFUTURO "Build the pinned diagnostic libfuturo SDK" OFF)
option(GS_PACKAGE_TESTS "Register the real-archive package tests" OFF)
set(GS_PACKAGE_OUT "${CMAKE_BINARY_DIR}/package" CACHE PATH "Package output directory")
set(GS_GLIBC_MAX "2.35" CACHE STRING "Maximum GLIBC symbol version")
set(GS_PACKAGE_PLATFORM "" CACHE STRING "Packaging platform id")

if(NOT GS_PACKAGE_PLATFORM)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
        set(GS_PACKAGE_PLATFORM "linux-x86_64")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "arm64")
        set(GS_PACKAGE_PLATFORM "macos-arm64")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Windows" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64)$")
        set(GS_PACKAGE_PLATFORM "windows-x86_64")
    else()
        message(STATUS "Packaging is unsupported on this host; set GS_PACKAGE_PLATFORM to package.")
    endif()
endif()

function(gs_c_target target)
    set_target_properties(${target} PROPERTIES
        C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
    if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
endfunction()

add_library(geosatchel-objects OBJECT src/machine.c src/tlcs900h.c src/k2ge.c src/sound.c src/z80.c src/psg.c src/console.c src/flash.c src/state.c src/version.c)
target_include_directories(geosatchel-objects PRIVATE include)
set_target_properties(geosatchel-objects PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
gs_c_target(geosatchel-objects)
add_library(geosatchel STATIC $<TARGET_OBJECTS:geosatchel-objects>)
target_include_directories(geosatchel PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
if(GS_TEST_VBLANK_MUTATION)
    target_compile_definitions(geosatchel-objects PRIVATE GS_VBLANK_TICK_OFFSET=1)
endif()
# The cancel in gs_power_off compiles out, restoring the pre-fix behaviour.
if(GS_TEST_POWER_ON_MUTATION)
    target_compile_definitions(geosatchel-objects PRIVATE GS_TEST_POWER_ON_MUTATION)
endif()
# Every consumer of the object library reports the same derived version.
target_compile_definitions(geosatchel-objects PRIVATE GS_VERSION="${PROJECT_VERSION}")

add_executable(geosatchel-diagnostic tools/diagnostic.c)
target_include_directories(geosatchel-diagnostic PRIVATE sdk/consumer)
target_link_libraries(geosatchel-diagnostic PRIVATE geosatchel)
gs_c_target(geosatchel-diagnostic)

if(BUILD_TESTING)
    set(fixture_dir "${CMAKE_CURRENT_BINARY_DIR}/fixtures")
    set(diag_cart "${fixture_dir}/color-diagnostic.ngc")
    set(original_rom "${fixture_dir}/original-diagnostic.bios")
    set(original_cart "${fixture_dir}/original-diagnostic.ngp")
    set(flash_cart "${fixture_dir}/flash-witness.ngc")
    set(boot_rom "${fixture_dir}/geosatchel-boot.bios")
    set(boot_cart "${fixture_dir}/boot-witness.ngc")
    set(progress_cart "${fixture_dir}/progress-witness.ngc")
    set(progress_8mbit_cart "${fixture_dir}/progress-8mbit-witness.ngc")
    set(progress_16mbit_cart "${fixture_dir}/progress-16mbit-witness.ngc")
    set(progress_32mbit_cart "${fixture_dir}/progress-32mbit-witness.ngc")
    set(lag3_cart "${fixture_dir}/lag3-witness.ngc")
    set(lag6_cart "${fixture_dir}/lag6-witness.ngc")
    set(flash_lag3_cart "${fixture_dir}/flash-lag3-witness.ngc")
    set(control_active_cart "${fixture_dir}/control-active.ngc")
    set(console_bios "${fixture_dir}/console-witness.bios")
    set(console_cart "${fixture_dir}/console-witness.ngc")
    set(console_foreign_bios "${fixture_dir}/console-foreign.bios")
    add_custom_command(OUTPUT "${diag_cart}" "${flash_cart}" "${boot_rom}" "${boot_cart}"
        "${original_rom}" "${original_cart}"
        "${progress_cart}" "${progress_8mbit_cart}" "${progress_16mbit_cart}" "${progress_32mbit_cart}"
        "${lag3_cart}" "${lag6_cart}" "${flash_lag3_cart}" "${control_active_cart}"
        "${console_bios}" "${console_cart}" "${console_foreign_bios}"
        COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tests/make-fixtures.py" "${fixture_dir}"
        DEPENDS tests/make-fixtures.py VERBATIM)
    add_custom_target(gs-fixtures ALL DEPENDS "${diag_cart}" "${flash_cart}" "${boot_rom}" "${boot_cart}"
        "${original_rom}" "${original_cart}"
        "${progress_cart}" "${progress_8mbit_cart}" "${progress_16mbit_cart}" "${progress_32mbit_cart}"
        "${lag3_cart}" "${lag6_cart}" "${flash_lag3_cart}" "${control_active_cart}"
        "${console_bios}" "${console_cart}" "${console_foreign_bios}")
    add_executable(gs-native-test tests/native.c)
    target_include_directories(gs-native-test PRIVATE src sdk/consumer)
    target_link_libraries(gs-native-test PRIVATE geosatchel)
    gs_c_target(gs-native-test)
    add_dependencies(gs-native-test gs-fixtures)
    add_test(NAME native COMMAND gs-native-test "${diag_cart}" "${flash_cart}")
    add_executable(gs-console-witness-test tests/console-witness.c)
    target_include_directories(gs-console-witness-test PRIVATE src sdk/consumer)
    target_link_libraries(gs-console-witness-test PRIVATE geosatchel)
    gs_c_target(gs-console-witness-test)
    add_dependencies(gs-console-witness-test gs-fixtures)
    add_test(NAME console-witness COMMAND gs-console-witness-test "${console_bios}" "${console_cart}" "${console_foreign_bios}")
    add_test(NAME diagnostic COMMAND geosatchel-diagnostic "${diag_cart}")
    add_test(NAME ci-budgets COMMAND Python3::Interpreter
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/ci-budgets.test.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/ci-budgets.py")
    add_test(NAME line-ratio COMMAND Python3::Interpreter
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/line-ratio.test.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/line-ratio.py")
    add_test(NAME package-tests COMMAND Python3::Interpreter
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/package.test.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/package.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/package-readme.md.in")
    add_test(NAME platform-checks COMMAND Python3::Interpreter
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/platform-checks.test.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-glibc.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-windows-crt.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-macos-arch.py")
    add_test(NAME package-workflow COMMAND Python3::Interpreter
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/package-workflow.test.py"
        "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME ci-gate COMMAND Python3::Interpreter
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/ci-gate.test.py"
        "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME diagnostic-doc COMMAND Python3::Interpreter
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostic-doc.test.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/diagnostic.md")
    add_test(NAME release-automation COMMAND Python3::Interpreter
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/release-automation.test.py"
        "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME release-publish COMMAND Python3::Interpreter
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/release-publish.test.py"
        "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME release-config COMMAND Python3::Interpreter
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/release-config.test.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/version.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/.release-please-config.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/.release-please-manifest.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/.github/workflows/release-please.yml")
    # The preflight is POSIX sh and drives throwaway git remotes, so Windows
    # never registers it; the test also skips itself if invoked there.
    if(UNIX)
        add_test(NAME release-preflight COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/release-preflight.test.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/release-preflight.sh")
        # The commit-type gate drives throwaway git repositories, and the
        # recovery record is a POSIX shell sequence, so neither is registered
        # on Windows.
        add_test(NAME release-commits COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/release-commits.test.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/release-commits.py")
        add_test(NAME release-recovery-doc COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/release-recovery-doc.test.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/docs/maintainer-workflow.md")
        # The installer is POSIX sh, so it is never registered on Windows.
        add_test(NAME install COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/install.test.py"
            "${CMAKE_CURRENT_SOURCE_DIR}")
        add_test(NAME install-receipt COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/install-receipt.test.py"
            "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    add_executable(gs-version-test tests/version.c)
    target_include_directories(gs-version-test PRIVATE include)
    target_link_libraries(gs-version-test PRIVATE geosatchel)
    gs_c_target(gs-version-test)
    add_test(NAME version COMMAND gs-version-test "${GS_VERSION}")
    add_test(NAME version-consistency COMMAND Python3::Interpreter
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/version-consistency.test.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/version.txt"
        "${CMAKE_CURRENT_BINARY_DIR}/adapters/libretro/geosatchel_libretro.info"
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/maintainer-workflow.md"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/package-preview.sh"
        "$<TARGET_FILE:gs-version-test>"
        "${PROJECT_VERSION}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/package.py")
    add_test(NAME original-runner COMMAND geosatchel-diagnostic --original-firmware
        "${original_rom}" "${original_cart}")
    add_executable(gs-state-test tests/state.c)
    target_include_directories(gs-state-test PRIVATE src)
    target_link_libraries(gs-state-test PRIVATE geosatchel)
    gs_c_target(gs-state-test)
    add_dependencies(gs-state-test gs-fixtures)
    add_test(NAME state COMMAND gs-state-test "${diag_cart}")
    add_executable(gs-audio-test tests/audio.c)
    target_include_directories(gs-audio-test PRIVATE src)
    target_link_libraries(gs-audio-test PRIVATE geosatchel)
    gs_c_target(gs-audio-test)
    add_dependencies(gs-audio-test gs-fixtures)
    add_test(NAME audio COMMAND gs-audio-test)
    add_executable(gs-boot-test tests/boot.c)
    target_include_directories(gs-boot-test PRIVATE src sdk/consumer)
    target_link_libraries(gs-boot-test PRIVATE geosatchel)
    gs_c_target(gs-boot-test)
    add_dependencies(gs-boot-test gs-fixtures)
    add_test(NAME firmware COMMAND gs-boot-test "${boot_rom}" "${boot_cart}")
    add_executable(gs-package-native tests/package-native.c)
    target_include_directories(gs-package-native PRIVATE src sdk/consumer)
    target_link_libraries(gs-package-native PRIVATE geosatchel)
    gs_c_target(gs-package-native)
    add_dependencies(gs-package-native gs-fixtures)
    add_test(NAME package-native COMMAND gs-package-native "${boot_rom}" "${boot_cart}")
    add_test(NAME firmware-runner COMMAND geosatchel-diagnostic --firmware "${boot_rom}" "${boot_cart}")
    set_tests_properties(diagnostic firmware-runner PROPERTIES
        PASS_REGULAR_EXPRESSION "frame=3 ticks=283250 overlap=#00ff00")
endif()

if(GS_BUILD_LIBFUTURO)
    add_subdirectory(sdk)
endif()

option(GS_BUILD_LIBRETRO "Build the shared libretro core" OFF)
if(GS_BUILD_LIBRETRO)
    add_subdirectory(adapters/libretro)
    if(GS_PACKAGE_PLATFORM)
        add_custom_target(gs-package
            COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tools/package.py" package
                --source "${CMAKE_CURRENT_SOURCE_DIR}"
                --build "${CMAKE_CURRENT_BINARY_DIR}"
                --platform "${GS_PACKAGE_PLATFORM}"
                --glibc-max "${GS_GLIBC_MAX}"
                --out "${GS_PACKAGE_OUT}"
            DEPENDS geosatchel-libretro
            COMMENT "Packaging ${GS_PACKAGE_PLATFORM}")
        if(TARGET gs-fixtures)
            add_dependencies(gs-package gs-fixtures)
        endif()
    endif()
endif()

# The ordinary diagnostic build runs on a newer host glibc, so only the
# packaging workflow, which builds in the recorded baseline container and runs
# gs-package first, enables this real-archive check.
if(BUILD_TESTING AND GS_PACKAGE_TESTS AND GS_BUILD_LIBRETRO)
    add_test(NAME package-allowlist COMMAND Python3::Interpreter
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/package.py" verify --out "${GS_PACKAGE_OUT}")
    # The platform constraint checks run on the real packaged core, so they are
    # gated with the packaging build: the ordinary diagnostic job links against
    # a newer host glibc and would fail the Linux floor.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_test(NAME package-linux-glibc COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-glibc.py"
            --core "$<TARGET_FILE:geosatchel-libretro>"
            --max "${GS_GLIBC_MAX}")
    elseif(APPLE)
        add_test(NAME package-macos-arch COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-macos-arch.py"
            --core "$<TARGET_FILE:geosatchel-libretro>"
            --expect arm64)
    elseif(WIN32)
        add_test(NAME package-windows-crt COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-windows-crt.py"
            --core "$<TARGET_FILE:geosatchel-libretro>"
            --linker "${CMAKE_LINKER}")
    endif()
endif()
