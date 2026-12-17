cmake_minimum_required(VERSION 3.25)
project(libfuturo_web_player LANGUAGES C)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  message(FATAL_ERROR "The reference player must be built with the pinned Emscripten SDK")
endif()

if(NOT DEFINED SDK_PREFIX)
  message(FATAL_ERROR "Set SDK_PREFIX to the relocated Geosatchel WASM SDK")
endif()
find_package(libfuturo CONFIG REQUIRED PATHS "${SDK_PREFIX}" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)

add_executable(libfuturo_web_player player.c)
target_link_libraries(libfuturo_web_player PRIVATE libfuturo::libfuturo)
target_compile_options(libfuturo_web_player PRIVATE
  -Wall -Wextra -Wconversion -Wshadow -Werror)
target_link_options(libfuturo_web_player PRIVATE
  "-sENVIRONMENT=web"
  "-sMODULARIZE=1"
  "-sEXPORT_ES6=1"
  "-sEXPORT_NAME=createLibFuturoWebPlayer"
  "-sEXPORTED_FUNCTIONS=_main,_malloc,_free"
  "-sEXPORTED_RUNTIME_METHODS=HEAPU8,HEAP16"
  "-sALLOW_MEMORY_GROWTH=1"
  "-sEXIT_RUNTIME=0"
  "-sSTACK_SIZE=262144"
  "-sERROR_ON_UNDEFINED_SYMBOLS=1")
set_target_properties(libfuturo_web_player PROPERTIES
  OUTPUT_NAME player-wasm
  SUFFIX .mjs
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/assets")

foreach(_asset index.html player.mjs player.css saves.mjs)
  configure_file("${CMAKE_CURRENT_SOURCE_DIR}/${_asset}"
    "${CMAKE_BINARY_DIR}/assets/${_asset}" COPYONLY)
endforeach()
