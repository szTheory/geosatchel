set(retro_revision ae22debd425c33fe355ac2e51d9a140d7e8b3fa6)
set(retro_include "${CMAKE_CURRENT_BINARY_DIR}/include")
file(MAKE_DIRECTORY "${retro_include}")
# A dropped download must not fail a long run: keep a verified copy, else try
# three times and verify what arrived.
function(gs_pinned_download url path sha256)
    set(actual "")
    foreach(attempt RANGE 1 3)
        if(EXISTS "${path}")
            file(SHA256 "${path}" actual)
        endif()
        if(actual STREQUAL sha256)
            return()
        endif()
        if(attempt GREATER 1)
            execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 5)
        endif()
        file(DOWNLOAD "${url}" "${path}" STATUS status TLS_VERIFY ON)
    endforeach()
    file(SHA256 "${path}" actual)
    if(NOT actual STREQUAL sha256)
        message(FATAL_ERROR "${url} did not match its pinned SHA-256: ${status}")
    endif()
endfunction()

gs_pinned_download(
    "https://raw.githubusercontent.com/libretro/libretro-common/${retro_revision}/include/libretro.h"
    "${retro_include}/libretro.h"
    469b0fbe2919ca9f5372b48a94ff8af51f70ee00c364798ec70670ecf6b7f9da)

add_library(geosatchel-libretro SHARED core.c)
set_target_properties(geosatchel-libretro PROPERTIES
    C_VISIBILITY_PRESET hidden PREFIX "" OUTPUT_NAME geosatchel_libretro)
target_include_directories(geosatchel-libretro PRIVATE "${retro_include}")
target_link_libraries(geosatchel-libretro PRIVATE geosatchel)
gs_c_target(geosatchel-libretro)
install(TARGETS geosatchel-libretro LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}/libretro"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}/libretro")
install(FILES "${PROJECT_BINARY_DIR}/adapters/libretro/geosatchel_libretro.info"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/libretro")

if(UNIX)
    set(digest_revision ee59aae281ff2d21a157c5aa2377197994fec559)
    set(digest_url "https://raw.githubusercontent.com/szTheory/libfuturo/${digest_revision}/src")
    gs_pinned_download("${digest_url}/sha256.c" "${retro_include}/sha256.c"
        749ea201b205b6084388d5800edc42b00bb844aef4818b77a85d232058ed494f)
    gs_pinned_download("${digest_url}/sha256.h" "${retro_include}/sha256.h"
        dd159a6488d6e5e394f3ecfd0b02e856f49b433845898a8faef6886446f65935)
    target_sources(geosatchel-libretro PRIVATE save.c "${retro_include}/sha256.c")
    target_compile_definitions(geosatchel-libretro PRIVATE GS_RETRO_PERSISTENCE)
    if(GS_TEST_RESET_MUTATION)
        target_compile_definitions(geosatchel-libretro PRIVATE GS_RESET_MUTATION)
    endif()
endif()

if(BUILD_TESTING)
    add_executable(gs-libretro-probe "${PROJECT_SOURCE_DIR}/tools/libretro-probe.c")
    target_include_directories(gs-libretro-probe PRIVATE "${retro_include}"
        "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/sdk/consumer")
    target_link_libraries(gs-libretro-probe PRIVATE geosatchel-libretro)
    gs_c_target(gs-libretro-probe)
    if(UNIX)
        # Response mode hashes each displayed frame with the pinned libfuturo
        # SHA-256. The core hides its copy of the symbol, so the source is
        # compiled into the probe; non-UNIX builds keep the positional probe.
        target_sources(gs-libretro-probe PRIVATE "${retro_include}/sha256.c")
        target_compile_definitions(gs-libretro-probe PRIVATE GS_PROBE_RESPONSE)
        # --core loads a published core archive with dlopen.
        target_link_libraries(gs-libretro-probe PRIVATE ${CMAKE_DL_LIBS})
    endif()
    add_executable(gs-libretro-test "${PROJECT_SOURCE_DIR}/tests/libretro.c")
    target_include_directories(gs-libretro-test PRIVATE "${retro_include}" "${PROJECT_SOURCE_DIR}/sdk/consumer")
    target_link_libraries(gs-libretro-test PRIVATE geosatchel-libretro)
    gs_c_target(gs-libretro-test)
    add_dependencies(gs-libretro-test gs-fixtures)
    add_test(NAME libretro COMMAND gs-libretro-test "${diag_cart}" "${boot_cart}" "${fixture_dir}")
    add_executable(gs-libretro-audio-test "${PROJECT_SOURCE_DIR}/tests/libretro-audio.c")
    target_include_directories(gs-libretro-audio-test PRIVATE "${retro_include}"
        "${PROJECT_SOURCE_DIR}/sdk/consumer")
    target_link_libraries(gs-libretro-audio-test PRIVATE geosatchel-libretro)
    gs_c_target(gs-libretro-audio-test)
    add_dependencies(gs-libretro-audio-test gs-fixtures)
    add_test(NAME libretro-audio COMMAND gs-libretro-audio-test "${diag_cart}")
    # The run-ahead test drives the flash-persistence path, which is POSIX only
    # (save.c is built only under UNIX). The Windows archive ships without
    # cartridge flash persistence, so this verification target is POSIX only.
    if(UNIX)
        set(runahead_save "${CMAKE_CURRENT_BINARY_DIR}/runahead-save")
        file(MAKE_DIRECTORY "${runahead_save}")
        add_executable(gs-libretro-runahead-test "${PROJECT_SOURCE_DIR}/tests/libretro-runahead.c")
        target_include_directories(gs-libretro-runahead-test PRIVATE "${retro_include}"
            "${PROJECT_SOURCE_DIR}/sdk/consumer")
        target_link_libraries(gs-libretro-runahead-test PRIVATE geosatchel-libretro)
        gs_c_target(gs-libretro-runahead-test)
        add_dependencies(gs-libretro-runahead-test gs-fixtures)
        add_test(NAME runahead COMMAND gs-libretro-runahead-test "${fixture_dir}" "${runahead_save}"
            "${lag3_cart}" "${lag6_cart}" "${flash_lag3_cart}")
    endif()
    add_executable(gs-libretro-info-test "${PROJECT_SOURCE_DIR}/tests/libretro-info.c")
    target_include_directories(gs-libretro-info-test PRIVATE "${retro_include}"
        "${PROJECT_SOURCE_DIR}/include")
    target_link_libraries(gs-libretro-info-test PRIVATE geosatchel-libretro)
    target_compile_definitions(gs-libretro-info-test PRIVATE
        GS_EXPECTED_VERSION="${PROJECT_VERSION}")
    gs_c_target(gs-libretro-info-test)
    add_test(NAME libretro-info COMMAND gs-libretro-info-test
        "${PROJECT_BINARY_DIR}/adapters/libretro/geosatchel_libretro.info")
    add_test(NAME sweep COMMAND Python3::Interpreter
        "${PROJECT_SOURCE_DIR}/tests/sweep.test.py" "$<TARGET_FILE:gs-libretro-probe>"
        "${fixture_dir}" "${boot_cart}" "${lag3_cart}" "${control_active_cart}")
endif()

if(BUILD_TESTING AND UNIX)
    add_executable(gs-console-file-test "${PROJECT_SOURCE_DIR}/tests/console-file.c"
        save.c "${retro_include}/sha256.c")
    target_include_directories(gs-console-file-test PRIVATE "${retro_include}" "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(gs-console-file-test PRIVATE geosatchel)
    gs_c_target(gs-console-file-test)
    add_test(NAME console-file COMMAND gs-console-file-test)
    # The console file journey runs through the real adapter in fresh
    # processes, so save.c (POSIX only) is part of the proof.
    add_executable(gs-libretro-console-test "${PROJECT_SOURCE_DIR}/tests/libretro-console.c")
    target_include_directories(gs-libretro-console-test PRIVATE "${retro_include}"
        "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/sdk/consumer")
    target_link_libraries(gs-libretro-console-test PRIVATE geosatchel-libretro)
    gs_c_target(gs-libretro-console-test)
    add_dependencies(gs-libretro-console-test gs-fixtures)
    add_test(NAME console-journey COMMAND Python3::Interpreter
        "${PROJECT_SOURCE_DIR}/tests/console-journey.py" "$<TARGET_FILE:gs-libretro-console-test>"
        "${fixture_dir}")
    # The response probe hashes frames with the pinned SHA-256 (UNIX only), so
    # this proof runs only where the probe carries response mode.
    add_test(NAME probe-response COMMAND Python3::Interpreter
        "${PROJECT_SOURCE_DIR}/tests/probe-response.test.py" "$<TARGET_FILE:gs-libretro-probe>"
        "${fixture_dir}" "${console_bios}" "${console_foreign_bios}" "${console_cart}"
        "${lag6_cart}" "${boot_rom}")
    add_executable(gs-fuzz-test "${PROJECT_SOURCE_DIR}/tests/fuzz.c"
        save.c "${retro_include}/sha256.c")
    target_include_directories(gs-fuzz-test PRIVATE "${retro_include}"
        "${CMAKE_CURRENT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/include"
        "${PROJECT_SOURCE_DIR}/src")
    target_link_libraries(gs-fuzz-test PRIVATE geosatchel)
    gs_c_target(gs-fuzz-test)
    add_dependencies(gs-fuzz-test gs-fixtures)
    add_test(NAME fuzz COMMAND gs-fuzz-test "${fixture_dir}")
    # Fuzz has a per-case time limit, so it runs alone under parallel ctest.
    set_tests_properties(fuzz PROPERTIES RUN_SERIAL TRUE)
    add_executable(gs-libretro-save-test "${PROJECT_SOURCE_DIR}/tests/libretro-save.c")
    target_include_directories(gs-libretro-save-test PRIVATE "${retro_include}"
        "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/sdk/consumer")
    target_link_libraries(gs-libretro-save-test PRIVATE geosatchel-libretro)
    gs_c_target(gs-libretro-save-test)
    add_dependencies(gs-libretro-save-test gs-fixtures)
    add_test(NAME save-restart COMMAND Python3::Interpreter
        "${PROJECT_SOURCE_DIR}/tests/save-restart.py" "$<TARGET_FILE:gs-libretro-save-test>"
        "${fixture_dir}" "${progress_cart}" 1 0x78100)
    add_test(NAME save-restart-8mbit COMMAND Python3::Interpreter
        "${PROJECT_SOURCE_DIR}/tests/save-restart.py" "$<TARGET_FILE:gs-libretro-save-test>"
        "${fixture_dir}" "${progress_8mbit_cart}" 2 0xfa100)
    add_test(NAME save-restart-16mbit COMMAND Python3::Interpreter
        "${PROJECT_SOURCE_DIR}/tests/save-restart.py" "$<TARGET_FILE:gs-libretro-save-test>"
        "${fixture_dir}" "${progress_16mbit_cart}" 3 0x1fa100)
    add_test(NAME save-restart-32mbit COMMAND Python3::Interpreter
        "${PROJECT_SOURCE_DIR}/tests/save-restart.py" "$<TARGET_FILE:gs-libretro-save-test>"
        "${fixture_dir}" "${progress_32mbit_cart}" 4 0x3fa100)
endif()

# Start the two slowest tests first so parallel ctest does not end on them.
if(BUILD_TESTING AND UNIX)
    set_tests_properties(sweep runahead PROPERTIES COST 1000)
endif()

if(BUILD_TESTING AND UNIX)
    add_executable(gs-package-check "${PROJECT_SOURCE_DIR}/tools/package-check.c")
    target_include_directories(gs-package-check PRIVATE "${retro_include}"
        "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/sdk/consumer")
    target_link_libraries(gs-package-check PRIVATE ${CMAKE_DL_LIBS})
    target_compile_definitions(gs-package-check PRIVATE
        GS_EXPECTED_VERSION="${PROJECT_VERSION}")
    gs_c_target(gs-package-check)
endif()
