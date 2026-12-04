# This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
# was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
# SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
cmake_minimum_required(VERSION 3.20)
project(Lightstop VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

include(GNUInstallDirs)
find_package(PkgConfig REQUIRED)
pkg_check_modules(DRM REQUIRED IMPORTED_TARGET libdrm)
pkg_check_modules(GBM REQUIRED IMPORTED_TARGET gbm)
pkg_check_modules(EGL REQUIRED IMPORTED_TARGET egl)
pkg_check_modules(GLES REQUIRED IMPORTED_TARGET glesv2)
pkg_check_modules(VA REQUIRED IMPORTED_TARGET libva libva-drm)
pkg_check_modules(AV REQUIRED IMPORTED_TARGET libavcodec libavformat libavutil)
pkg_check_modules(PW REQUIRED IMPORTED_TARGET libpipewire-0.3)
pkg_check_modules(CAP REQUIRED IMPORTED_TARGET libcap)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)

set(LIGHTSTOP_LIBEXECDIR "${CMAKE_INSTALL_FULL_LIBDIR}/lightstop")
set(WARN -Wall -Wextra -Wno-missing-field-initializers)

# Privileged helper: tiny, only libdrm + libcap. Installed with cap_sys_admin+ep.
add_executable(lightstop-kms src/kms/lightstop-kms.cpp)
target_link_libraries(lightstop-kms PRIVATE PkgConfig::DRM PkgConfig::CAP)
target_compile_options(lightstop-kms PRIVATE ${WARN} -fstack-protector-strong -D_FORTIFY_SOURCE=3)
target_link_options(lightstop-kms PRIVATE -Wl,-z,relro,-z,now -pie)
set_target_properties(lightstop-kms PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_executable(lightstop
  src/common/util.cpp
  src/common/keys.cpp
  src/capture/kms_client.cpp
  src/gpu/converter.cpp
  src/encode/video_encoder.cpp
  src/encode/audio_encoder.cpp
  src/audio/pw_capture.cpp
  src/audio/app_audio.cpp
  src/replay/ring.cpp
  src/replay/writer.cpp
  src/daemon/config.cpp
  src/daemon/paths.cpp
  src/daemon/engine.cpp
  src/daemon/hotkeys.cpp
  src/capture/windows.cpp
  src/daemon/main.cpp)

# Per-app video on KDE Plasma: KWin's window screencast protocol (build-time only: plasma-wayland-protocols).
pkg_check_modules(WAYLAND IMPORTED_TARGET wayland-client)
find_program(WAYLAND_SCANNER wayland-scanner)
find_file(ZKDE_SCREENCAST_XML zkde-screencast-unstable-v1.xml
  PATHS /usr/share/plasma-wayland-protocols /usr/local/share/plasma-wayland-protocols)
if(WAYLAND_FOUND AND WAYLAND_SCANNER AND ZKDE_SCREENCAST_XML)
  enable_language(C)
  set(PROTO_DIR ${CMAKE_CURRENT_BINARY_DIR}/protocols)
  file(MAKE_DIRECTORY ${PROTO_DIR})
  add_custom_command(OUTPUT ${PROTO_DIR}/zkde-screencast-unstable-v1-client-protocol.h ${PROTO_DIR}/zkde-screencast-unstable-v1-protocol.c
    COMMAND ${WAYLAND_SCANNER} client-header ${ZKDE_SCREENCAST_XML} ${PROTO_DIR}/zkde-screencast-unstable-v1-client-protocol.h
    COMMAND ${WAYLAND_SCANNER} private-code ${ZKDE_SCREENCAST_XML} ${PROTO_DIR}/zkde-screencast-unstable-v1-protocol.c
    DEPENDS ${ZKDE_SCREENCAST_XML})
  target_sources(lightstop PRIVATE src/capture/window_capture.cpp ${PROTO_DIR}/zkde-screencast-unstable-v1-protocol.c)
  target_include_directories(lightstop PRIVATE ${PROTO_DIR})
  target_link_libraries(lightstop PRIVATE PkgConfig::WAYLAND)
  target_compile_definitions(lightstop PRIVATE LIGHTSTOP_WINDOW_CAPTURE=1)
  message(STATUS "Per-app video capture (KDE): enabled")
else()
  message(STATUS "Per-app video capture (KDE): disabled (needs wayland-client, wayland-scanner, plasma-wayland-protocols)")
endif()

target_compile_definitions(lightstop PRIVATE
  LIGHTSTOP_VERSION="${PROJECT_VERSION}"
  LIGHTSTOP_LIBEXECDIR="${LIGHTSTOP_LIBEXECDIR}")
target_compile_options(lightstop PRIVATE ${WARN})
target_link_libraries(lightstop PRIVATE PkgConfig::DRM PkgConfig::GBM PkgConfig::EGL PkgConfig::GLES
  PkgConfig::VA PkgConfig::AV PkgConfig::PW PkgConfig::GIO pthread)

install(TARGETS lightstop RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS lightstop-kms RUNTIME DESTINATION ${LIGHTSTOP_LIBEXECDIR})
install(FILES packaging/app-io.github.ultiminium.Lightstop.service DESTINATION ${CMAKE_INSTALL_LIBDIR}/systemd/user)
install(FILES packaging/io.github.ultiminium.Lightstop.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
# Starts with the desktop session through XDG autostart (users can switch it off in their desktop's Autostart
# settings). Same desktop id as the application entry, so the session launches it under Lightstop's app id.
install(FILES packaging/io.github.ultiminium.Lightstop-autostart.desktop
  DESTINATION ${CMAKE_INSTALL_FULL_SYSCONFDIR}/xdg/autostart RENAME io.github.ultiminium.Lightstop.desktop)
# File capabilities cannot be set by an unprivileged staging install (DESTDIR packaging); distro packages set
# them in their post-install hook. A direct `sudo cmake --install` sets them here.
install(CODE "
  if(NOT DEFINED ENV{DESTDIR} OR \"\$ENV{DESTDIR}\" STREQUAL \"\")
    execute_process(COMMAND setcap cap_sys_admin+ep \"${LIGHTSTOP_LIBEXECDIR}/lightstop-kms\" RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
      message(WARNING \"setcap failed: run  sudo setcap cap_sys_admin+ep ${LIGHTSTOP_LIBEXECDIR}/lightstop-kms\")
    endif()
  endif()")

# The app (window, clips, settings, tray). The daemon and command line build without Qt.
option(LIGHTSTOP_APP "Build the Lightstop app (needs Qt 6)" ON)
if(LIGHTSTOP_APP)
  pkg_check_modules(SWS REQUIRED IMPORTED_TARGET libswscale)
  add_subdirectory(src/app)
endif()

# Tests: logic whose bugs would only show as broken clips (ring, audio timeline, clips folder rule, config).
include(CTest)
if(BUILD_TESTING)
  add_executable(lightstop-tests tests/test_core.cpp
    src/common/util.cpp src/common/keys.cpp src/replay/ring.cpp src/encode/audio_encoder.cpp src/daemon/config.cpp
    src/daemon/paths.cpp)
  target_compile_options(lightstop-tests PRIVATE ${WARN})
  target_link_libraries(lightstop-tests PRIVATE PkgConfig::AV PkgConfig::PW pthread)
  add_test(NAME core COMMAND lightstop-tests)
  if(LIGHTSTOP_APP)
    find_package(Qt6 REQUIRED COMPONENTS Core Qml)
    # Render jobs: real FFmpeg renders of a generated clip (needs ffmpeg/ffprobe; a few seconds).
    add_executable(lightstop-render-tests tests/test_render.cpp src/app/render.cpp src/app/render.hpp)
    set_target_properties(lightstop-render-tests PROPERTIES AUTOMOC ON)
    target_link_libraries(lightstop-render-tests PRIVATE Qt6::Core Qt6::Qml)
    add_test(NAME render COMMAND lightstop-render-tests)
  endif()
endif()
