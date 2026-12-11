set(retro_revision ae22debd425c33fe355ac2e51d9a140d7e8b3fa6)
set(retro_include "${CMAKE_CURRENT_BINARY_DIR}/include")
file(MAKE_DIRECTORY "${retro_include}")
file(DOWNLOAD
    "https://raw.githubusercontent.com/libretro/libretro-common/${retro_revision}/include/libretro.h"
    "${retro_include}/libretro.h"
    EXPECTED_HASH SHA256=469b0fbe2919ca9f5372b48a94ff8af51f70ee00c364798ec70670ecf6b7f9da
    TLS_VERIFY ON)

add_library(geosatchel-libretro SHARED core.c)
set_target_properties(geosatchel-libretro PROPERTIES
    C_VISIBILITY_PRESET hidden PREFIX "" OUTPUT_NAME geosatchel_libretro)
target_include_directories(geosatchel-libretro PRIVATE "${retro_include}")
target_link_libraries(geosatchel-libretro PRIVATE geosatchel)
gs_c_target(geosatchel-libretro)

if(BUILD_TESTING)
    add_executable(gs-libretro-test "${PROJECT_SOURCE_DIR}/tests/libretro.c")
    target_include_directories(gs-libretro-test PRIVATE "${retro_include}" "${PROJECT_SOURCE_DIR}/sdk/consumer")
    target_link_libraries(gs-libretro-test PRIVATE geosatchel-libretro)
    gs_c_target(gs-libretro-test)
    add_dependencies(gs-libretro-test gs-fixtures)
    add_test(NAME libretro COMMAND gs-libretro-test "${diag_cart}" "${boot_cart}" "${fixture_dir}")
endif()
