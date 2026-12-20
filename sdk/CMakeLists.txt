include(FetchContent)
find_program(GS_PATCH_EXECUTABLE patch REQUIRED)

set(sdk_revision ee59aae281ff2d21a157c5aa2377197994fec559)
set(sdk_sha256 34de4112b8cdf5f30d1eef137b5d34f4e876f46ca9270a97bde746f059fc6824)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
FetchContent_Declare(gs_sdk_upstream
    URL "https://codeload.github.com/szTheory/libfuturo/tar.gz/${sdk_revision}"
    URL_HASH "SHA256=${sdk_sha256}"
    SOURCE_SUBDIR gs-no-upstream-build)
FetchContent_MakeAvailable(gs_sdk_upstream)

# Apply only the profile registration overlay. Keep the upstream archive and
# any developer checkout intact, including when this build is reconfigured.
set(dispatcher_dir "${CMAKE_CURRENT_BINARY_DIR}/dispatcher")
file(MAKE_DIRECTORY "${dispatcher_dir}/src")
configure_file("${gs_sdk_upstream_SOURCE_DIR}/src/synthetic.c"
    "${dispatcher_dir}/src/synthetic.c" COPYONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS geosatchel.patch)
execute_process(COMMAND "${GS_PATCH_EXECUTABLE}" -s -f -p1 -i
    "${CMAKE_CURRENT_SOURCE_DIR}/geosatchel.patch"
    WORKING_DIRECTORY "${dispatcher_dir}" COMMAND_ERROR_IS_FATAL ANY)

add_library(libfuturo STATIC "${dispatcher_dir}/src/synthetic.c" profile.c
    $<TARGET_OBJECTS:geosatchel-objects>)
add_library(libfuturo::libfuturo ALIAS libfuturo)
set_target_properties(libfuturo PROPERTIES OUTPUT_NAME futuro)
target_include_directories(libfuturo
    PUBLIC "$<BUILD_INTERFACE:${gs_sdk_upstream_SOURCE_DIR}/include>" "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
    PRIVATE "${gs_sdk_upstream_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}"
            "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/src")
# The guard excludes the stock dispatcher’s native NES dependency.
set(identity "${sdk_revision}")
foreach(source IN ITEMS geosatchel.patch profile.c profile.h
        ../src/machine.c ../src/tlcs900h.c ../src/k2ge.c ../src/sound.c ../src/z80.c ../src/psg.c ../src/console.c
        ../src/flash.c ../src/pocket.h ../include/geosatchel.h
        ../src/version.c ../version.txt)
    set(path "${CMAKE_CURRENT_SOURCE_DIR}/${source}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
    file(SHA256 "${path}" digest)
    string(APPEND identity ":${digest}")
endforeach()
string(SHA256 profile_identity "${identity}")
target_compile_definitions(libfuturo PRIVATE LF_WEB_BUILD
    "GS_LIBFUTURO_BUILD_ID=\"${profile_identity}\"")
set_target_properties(libfuturo PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)

install(TARGETS libfuturo EXPORT geosatchelLibfuturo
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(EXPORT geosatchelLibfuturo FILE libfuturoConfig.cmake NAMESPACE libfuturo::
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/libfuturo")
install(FILES "${gs_sdk_upstream_SOURCE_DIR}/include/libfuturo/libfuturo.h"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/libfuturo")
install(FILES "${gs_sdk_upstream_SOURCE_DIR}/LICENSE"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/libfuturo")
install(FILES "${PROJECT_SOURCE_DIR}/LICENSE"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/geosatchel")

if(BUILD_TESTING)
    add_subdirectory(consumer)
    add_dependencies(gs-sdk-consumer gs-fixtures)
    add_test(NAME sdk-source COMMAND gs-sdk-consumer "${diag_cart}")
    add_dependencies(gs-sdk-package gs-fixtures)
    add_test(NAME sdk-package COMMAND gs-sdk-package "${boot_rom}" "${boot_cart}")
    add_test(NAME sdk-original COMMAND gs-sdk-package --original "${original_rom}" "${original_cart}")
    add_test(NAME sdk-package-media COMMAND gs-sdk-package "${boot_rom}" "${boot_cart}"
        "${progress_cart}" 0x78100)
endif()
