# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Andy Taylor
cmake_minimum_required(VERSION 3.21)
project(Violetbox VERSION 1.0 DESCRIPTION "SGI Indigo, Indy, Indigo2 and Onyx emulator" LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

# The version as shown (a stage such as "-beta" may follow the project version).
set(VB_VERSION "${PROJECT_VERSION}")

# The window's keyboard needs the key codes of X11 or Wayland.
if(NOT UNIX OR APPLE)
  message(FATAL_ERROR "Violetbox runs on Linux only")
endif()
find_package(Qt6 6.4 REQUIRED COMPONENTS Core Widgets OpenGLWidgets)
find_package(SDL3 CONFIG REQUIRED)

option(VB_BUILD_TESTS "Build unit tests" ON)
option(VB_WERROR "Treat warnings as errors" OFF)

add_library(vb_warnings INTERFACE)
if(MINGW)
  # The C99-conforming printf family (%zu, %lld), as the code expects.
  add_compile_definitions(__USE_MINGW_ANSI_STDIO=1)
endif()
if(MSVC)
  target_compile_options(vb_warnings INTERFACE /W4 /permissive- /Zc:__cplusplus)
  if(VB_WERROR)
    target_compile_options(vb_warnings INTERFACE /WX)
  endif()
else()
  target_compile_options(vb_warnings INTERFACE -Wall -Wextra -Wshadow -Wnon-virtual-dtor)
  if(VB_WERROR)
    target_compile_options(vb_warnings INTERFACE -Werror)
  endif()
endif()

add_library(vb_emu STATIC
  src/core/host_memory.cpp
  src/core/log.cpp
  src/core/pacer.cpp
  src/core/scheduler.cpp
  src/core/command_queue.cpp
  src/core/worker_pool.cpp
  src/firmware/arcs.cpp
  src/firmware/serial_input.cpp
  src/firmware/font.cpp
  src/firmware/letters.cpp
  src/firmware/shape.cpp
  src/firmware/program.cpp
  src/firmware/screen.cpp
  src/firmware/volume.cpp
  src/jit/exec_buffer.cpp
  src/mem/bus.cpp
  src/cpu/dsp56001/dsp56001.cpp
  src/cpu/r3000/r3000.cpp
  src/cpu/r3000/r3010.cpp
  src/cpu/r4000/r4000.cpp
  src/cpu/r4000/disasm.cpp
  src/cpu/r4000/fpu.cpp
  src/cpu/r4000/jit_x64.cpp
  src/cpu/r4000/jit_a64.cpp
  src/cpu/r4000/jit_plan.cpp
  src/devices/dp8572.cpp
  src/devices/ds1386.cpp
  src/devices/eeprom93cxx.cpp
  src/devices/kbc8042.cpp
  src/devices/pit8254.cpp
  src/devices/scsi_disk.cpp
  src/devices/seeq8003.cpp
  src/devices/serial_keyboard.cpp
  src/devices/test_device.cpp
  src/devices/wd33c93.cpp
  src/devices/wd95a.cpp
  src/devices/z85230.cpp
  src/machine/ip12/ethernet.cpp
  src/machine/ip12/hpc1.cpp
  src/machine/ip12/indigo.cpp
  src/machine/ip12/int2.cpp
  src/machine/ip12/lg1.cpp
  src/machine/ip12/pic1.cpp
  src/machine/ip12/sound.cpp
  src/machine/ip19/audio_board.cpp
  src/machine/ip19/builtin_prom.cpp
  src/machine/ip19/enet.cpp
  src/machine/ip19/ip19.cpp
  src/machine/ip19/s1.cpp
  src/machine/ip19/roms.cpp
  src/machine/ip19/venice.cpp
  src/machine/ip19/venice_gl.cpp
  src/machine/ip19/venice_iris.cpp
  src/machine/ip19/venice_gl_gpu.cpp
  src/machine/ip19/venice_gpu.cpp
  src/machine/ip19/venice_modes.cpp
  src/machine/ip19/venice_pixels.cpp
  src/machine/ip19/venice_raster.cpp
  src/machine/ip22/gr2.cpp
  src/machine/ip22/gr2_engine.cpp
  src/machine/ip22/gr2_gl.cpp
  src/machine/ip22/gr2_gl_gpu.cpp
  src/machine/ip22/gr2_gpu.cpp
  src/machine/ip22/gr2_raster.cpp
  src/machine/machine.cpp
  src/machine/ip22/hal2.cpp
  src/machine/ip22/hpc3.cpp
  src/machine/ip22/indy.cpp
  src/machine/ip22/ioc2.cpp
  src/machine/ip22/mc.cpp
  src/machine/ip22/impact.cpp
  src/machine/ip22/impact_ge.cpp
  src/machine/ip22/impact_gl.cpp
  src/machine/ip22/impact_gl_gpu.cpp
  src/machine/ip22/impact_gpu.cpp
  src/machine/ip22/impact_te.cpp
  src/machine/ip22/newport.cpp
  src/net/install_server.cpp
  src/net/nfs_server.cpp
  src/net/net_backend.cpp
  src/net/slirp_backend.cpp
  src/net/tap_backend.cpp
)
target_include_directories(vb_emu PUBLIC src)
target_link_libraries(vb_emu PRIVATE vb_warnings)
find_package(Threads REQUIRED)
target_link_libraries(vb_emu PUBLIC Threads::Threads)

# User-mode networking (optional)
option(VB_WITH_SLIRP "Build user-mode networking with libslirp" ON)
if(VB_WITH_SLIRP)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(SLIRP IMPORTED_TARGET slirp)
  endif()
  if(SLIRP_FOUND)
    target_compile_definitions(vb_emu PRIVATE VB_HAVE_SLIRP=1)
    target_link_libraries(vb_emu PUBLIC PkgConfig::SLIRP)
    if(WIN32)
      target_link_libraries(vb_emu PUBLIC ws2_32)  # the network thread's own sockets
    endif()
  else()
    message(WARNING "libslirp not found: building without user-mode networking")
  endif()
endif()

# GR2, IMPACT and RealityEngine2 draw on the host's graphics card: Vulkan, and glslc to compile the
# shaders into the program
find_package(Vulkan REQUIRED)
find_program(VB_GLSLC glslc REQUIRED)
set(VB_SHADER_OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/shaders)
set(VB_TILE_SHADERS ${CMAKE_CURRENT_SOURCE_DIR}/src/graphics/gpu)
set(VB_SHADERS_gr2 ip22/gr2_gpu)
set(VB_SHADERS_ip22 ip22/gpu)
set(VB_SHADERS_ip19 ip19/gpu)
foreach(board gr2 ip22 ip19)
  set(VB_SHADER_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/${VB_SHADERS_${board}})
  file(MAKE_DIRECTORY ${VB_SHADER_OUTPUT}/${board})
  # Sorting into tiles is the same for all boards; the rest is in the board's folder.
  set(VB_SHADERS ${VB_TILE_SHADERS}/small.comp ${VB_TILE_SHADERS}/large.comp ${VB_SHADER_SOURCES}/geometry.comp ${VB_SHADER_SOURCES}/draw.comp)
  foreach(source ${VB_SHADERS})
    get_filename_component(shader ${source} NAME_WE)
    add_custom_command(OUTPUT ${VB_SHADER_OUTPUT}/${board}/${shader}.spv.inc
      COMMAND ${VB_GLSLC} -O --target-env=vulkan1.2 -mfmt=c -I${VB_SHADER_SOURCES} -I${VB_TILE_SHADERS}
              ${source} -o ${VB_SHADER_OUTPUT}/${board}/${shader}.spv.inc
      DEPENDS ${source} ${VB_SHADER_SOURCES}/common.glsl ${VB_SHADER_SOURCES}/layout.h
              ${VB_TILE_SHADERS}/tiles.glsl ${VB_TILE_SHADERS}/tiles.h ${VB_TILE_SHADERS}/corners.glsl ${VB_TILE_SHADERS}/corners.h
      COMMENT "Compiling shader ${board}/${shader}.comp"
      VERBATIM)
    target_sources(vb_emu PRIVATE ${VB_SHADER_OUTPUT}/${board}/${shader}.spv.inc)
  endforeach()
endforeach()
target_include_directories(vb_emu PRIVATE ${VB_SHADER_OUTPUT})
target_sources(vb_emu PRIVATE src/core/vulkan_card.cpp src/graphics/tile_batch.cpp src/graphics/lighting.cpp)
target_link_libraries(vb_emu PUBLIC Vulkan::Vulkan)

# The FPUs rely on the host rounding mode and exception flags.
if(MSVC)
  set_source_files_properties(src/cpu/r3000/r3010.cpp src/cpu/r4000/fpu.cpp PROPERTIES COMPILE_OPTIONS "/fp:strict")
else()
  set_source_files_properties(src/cpu/r3000/r3010.cpp src/cpu/r4000/fpu.cpp PROPERTIES COMPILE_OPTIONS "-frounding-math;-ffp-contract=off")
endif()

# IMPACT's GL rasteriser runs its per-row loops several pixels at a time
# at -O3 (MSVC's /O2 already does).
if(NOT MSVC)
  set_source_files_properties(src/machine/ip22/impact_gl.cpp PROPERTIES COMPILE_OPTIONS "$<$<NOT:$<CONFIG:Debug>>:-O3>")
endif()

# Front-end pieces without a window: settings, power control, terminal screen
add_library(vb_app STATIC
  src/app/detach.cpp
  src/app/file_lock.cpp
  src/app/machines.cpp
  src/app/nvram_file.cpp
  src/app/options.cpp
  src/app/proms.cpp
  src/app/session.cpp
  src/app/settings.cpp
  src/app/terminal.cpp
)
target_link_libraries(vb_app PUBLIC vb_emu PRIVATE Qt6::Core vb_warnings)
target_compile_definitions(vb_app PRIVATE VB_VERSION="${VB_VERSION}")
if(WIN32)
  target_link_libraries(vb_app PRIVATE shell32 ole32)  # the user's folder
endif()

add_executable(violetbox src/app/main.cpp)
target_link_libraries(violetbox PRIVATE vb_app vb_warnings)
target_compile_definitions(violetbox PRIVATE VB_VERSION="${VB_VERSION}")

# The window (Qt 6), and the machine's sound and the key codes (SDL3)
add_library(vb_window STATIC
  src/app/sdl_io.cpp
  src/app/qt/emulation.cpp
  src/app/qt/machines_window.cpp
  src/app/qt/main_window.cpp
  src/app/qt/panel_display.cpp
  src/app/qt/pointer_steering.cpp
  src/app/qt/screen_widget.cpp
  src/app/qt/settings_dialog.cpp
  src/app/qt/terminal_window_qt.cpp
  src/app/qt/window.cpp
  src/app/qt/emulation.h
  src/app/qt/machines_window.h
  src/app/qt/main_window.h
  src/app/qt/screen_widget.h
  src/app/qt/settings_dialog.h
  src/app/qt/terminal_window_qt.h
)
set_target_properties(vb_window PROPERTIES AUTOMOC ON)
# (icon.png is icon.svg at 256 x 256.)
qt_add_resources(vb_window icon PREFIX "/" BASE graphics FILES graphics/icon.png)
target_compile_definitions(vb_window PRIVATE VB_VERSION="${VB_VERSION}")
target_link_libraries(vb_window PUBLIC vb_app SDL3::SDL3 Qt6::Widgets Qt6::OpenGLWidgets PRIVATE vb_warnings)
target_link_libraries(violetbox PRIVATE vb_window)

# With its icon in the desktop's menu and dock (cmake --install build)
include(GNUInstallDirs)
install(TARGETS violetbox)
install(FILES graphics/violetbox.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES graphics/icon.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps RENAME violetbox.svg)
install(FILES packaging/copyright DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/violetbox)

# The Debian package (cpack --config build/CPackConfig.cmake); its other dependencies are
# read from the program.
set(CPACK_GENERATOR DEB)
set(CPACK_PACKAGE_NAME violetbox)
set(CPACK_PACKAGE_CONTACT "Stefan Glasenhardt <glasen@users.noreply.github.com>")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/glasen/violetbox")
set(CPACK_PACKAGE_DESCRIPTION "Emulates the Silicon Graphics workstations Indigo, Indy, Indigo2 and Onyx
with their graphics boards, sound and network, and runs IRIX 4.0.5, 5.3 and 6.5.
A boot PROM is built in; IRIX itself is not included.")
set(CPACK_STRIP_FILES ON)
set(CPACK_INSTALL_DEFAULT_DIRECTORY_PERMISSIONS
  OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_SECTION otherosfs)
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "mesa-vulkan-drivers | vulkan-icd, qt6-wayland")
include(CPack)

if(VB_BUILD_TESTS)
  enable_testing()
  add_executable(vb_tests
    tests/test_main.cpp
    tests/cpu_tests.cpp
    tests/cpu_model_tests.cpp
    tests/dsp56001_tests.cpp
    tests/r3000_tests.cpp
    tests/r10000_tests.cpp
    tests/misc_tests.cpp
    tests/device_tests.cpp
    tests/fpu_cache_tests.cpp
    tests/ip12_tests.cpp
    tests/lg1_tests.cpp
    tests/ip19_tests.cpp
    tests/ip22_tests.cpp
    tests/impact_tests.cpp
    tests/newport_tests.cpp
    tests/gr2_tests.cpp
    tests/app_tests.cpp
    tests/firmware_tests.cpp
    tests/install_server_tests.cpp
    tests/nfs_server_tests.cpp
  )
  target_link_libraries(vb_tests PRIVATE vb_app vb_warnings)
  target_compile_definitions(vb_tests PRIVATE VB_TEST_TRACES="${CMAKE_CURRENT_SOURCE_DIR}/tests/traces")
  # Tests keep whole machines (over 1 MB each) on the stack; Windows gives
  # the main thread 1 MB by default.
  if(WIN32)
    if(MSVC)
      target_link_options(vb_tests PRIVATE /STACK:16777216)
    else()
      target_link_options(vb_tests PRIVATE -Wl,--stack,16777216)
    endif()
  endif()
  add_test(NAME vb_tests COMMAND vb_tests)
  # Runs the Onyx (IP19) without a window by a script of keys, clicks and pictures
  if(NOT WIN32)
    add_executable(vb_ip19 tests/ip19_run.cpp)
    target_link_libraries(vb_ip19 PRIVATE vb_app vb_warnings)
  endif()
endif()
