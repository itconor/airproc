cmake_minimum_required(VERSION 3.16)
cmake_policy(SET CMP0091 NEW)
project(airproc C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
if(MSVC)
  # Static runtime so the .exe needs no Visual C++ redistributable.
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  add_compile_options(/W3 /fp:fast /utf-8)
  add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
else()
  add_compile_options(-Wall -Wextra)
  set(CMAKE_CXX_FLAGS_RELEASE "-O3 -ffast-math")
endif()

add_library(airproc STATIC src/processor.cpp src/fm.cpp src/params.cpp src/sts_import.cpp src/mic.cpp src/finite.cpp)
# The tests for NaN and infinity must not be compiled with fast maths, which removes them (see include/airproc/finite.h).
if(MSVC)
  set_source_files_properties(src/finite.cpp PROPERTIES COMPILE_OPTIONS "/fp:precise")
else()
  set_source_files_properties(src/finite.cpp PROPERTIES COMPILE_OPTIONS "-fno-fast-math;-fno-finite-math-only")
endif()
target_include_directories(airproc PUBLIC include)

add_executable(airproc_cli tools/airproc_cli.cpp)
target_link_libraries(airproc_cli airproc)
set_target_properties(airproc_cli PROPERTIES OUTPUT_NAME airproc-offline)

add_executable(airproc_tune tools/tune.cpp)
target_link_libraries(airproc_tune airproc)
set_target_properties(airproc_tune PROPERTIES OUTPUT_NAME airproc-tune)

add_executable(airproc_selftest tools/selftest.cpp)
target_link_libraries(airproc_selftest airproc)
# main() keeps each test's processor on the stack: more than the 1 MB a Windows
# program gets unless it asks.
if(MSVC)
    target_link_options(airproc_selftest PRIVATE /STACK:16777216)
endif()

find_package(Threads REQUIRED)
add_executable(airproc_nettest tools/nettest.cpp)
target_include_directories(airproc_nettest PRIVATE app)
target_link_libraries(airproc_nettest Threads::Threads)
if(WIN32)
  target_link_libraries(airproc_nettest ws2_32 winmm iphlpapi)
endif()

add_executable(airproc_app app/main.cpp app/miniaudio_impl.c)
set_target_properties(airproc_app PROPERTIES OUTPUT_NAME airproc)
target_include_directories(airproc_app SYSTEM PRIVATE third_party/miniaudio)
target_link_libraries(airproc_app airproc Threads::Threads ${CMAKE_DL_LIBS})
if(APPLE)
  target_link_libraries(airproc_app "-framework Security" "-framework CoreFoundation")
endif()
if(WIN32)
  target_link_libraries(airproc_app ws2_32 winmm crypt32 iphlpapi)
endif()
if(UNIX AND NOT APPLE)
  target_link_libraries(airproc_app m)
endif()
# Where the page is looked for when there is no "web" folder beside the program.
# Packages are built with -DAIRPROC_WEB_DIR=web so no build-machine path ends up in them.
set(AIRPROC_WEB_DIR "${CMAKE_SOURCE_DIR}/web" CACHE STRING "Fallback folder for the web page")
target_compile_definitions(airproc_app PRIVATE AIRPROC_WEB_DIR="${AIRPROC_WEB_DIR}")

# The presets in presets/ are built into the program, which puts any it has not
# put there before into a station's preset list when it starts.  A new or
# changed file there makes CMake configure again.
file(GLOB AIRPROC_SHIPPED_PRESETS CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/presets/*.preset")
list(SORT AIRPROC_SHIPPED_PRESETS)
set(_shipped "")
foreach(_f IN LISTS AIRPROC_SHIPPED_PRESETS)
  get_filename_component(_n "${_f}" NAME)
  string(REGEX REPLACE "\\.preset$" "" _n "${_n}")
  file(READ "${_f}" _body)
  string(APPEND _shipped "{\"${_n}\", R\"AIRPROC_PRESET(${_body})AIRPROC_PRESET\"},\n")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_f}")
endforeach()
file(WRITE "${CMAKE_BINARY_DIR}/shipped_presets.inc.new" "${_shipped}")
configure_file("${CMAKE_BINARY_DIR}/shipped_presets.inc.new" "${CMAKE_BINARY_DIR}/generated/shipped_presets.inc" COPYONLY)
target_include_directories(airproc_app PRIVATE "${CMAKE_BINARY_DIR}/generated")
target_include_directories(airproc_selftest PRIVATE "${CMAKE_BINARY_DIR}/generated")

# The git commit, shown on the About page.  Read when CMake configures; a new
# commit makes it configure again.  A source copy without .git gets none,
# unless one is given with -DAIRPROC_COMMIT=abc1234 (the Docker build does).
find_package(Git QUIET)
if(NOT AIRPROC_COMMIT AND GIT_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/.git")
  execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
                  OUTPUT_VARIABLE AIRPROC_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  if(EXISTS "${CMAKE_SOURCE_DIR}/.git/logs/HEAD")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/.git/logs/HEAD")
  endif()
endif()
if(AIRPROC_COMMIT)
  target_compile_definitions(airproc_app PRIVATE AIRPROC_COMMIT="${AIRPROC_COMMIT}")
endif()

enable_testing()
add_test(NAME selftest COMMAND airproc_selftest)
add_test(NAME nettest COMMAND airproc_nettest)
