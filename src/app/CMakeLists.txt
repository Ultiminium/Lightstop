# This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
# was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
# SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
# The Lightstop app (Qt 6 / QML): window, clips gallery, settings, tray icon.
find_package(Qt6 6.5 REQUIRED COMPONENTS Quick QuickControls2 Widgets DBus OpenGL)
pkg_check_modules(MPV REQUIRED IMPORTED_TARGET mpv)
qt_standard_project_setup(REQUIRES 6.5)

qt_add_executable(lightstop-app
  main.cpp
  ../common/util.cpp
  ../common/keys.cpp
  ../daemon/config.cpp)

set(LS_QML Main HomePage ClipsPage RenderPage SettingsPage Theme Icon Card LButton LSwitch Choice SettingRow SettingsCard
  KeyCaps KeyRecorder ToolTipText NavButton Toast ClipCard ChecksDialog RenameDialog ViewerPage)
set(LS_QML_FILES)
foreach(f ${LS_QML})
  list(APPEND LS_QML_FILES qml/${f}.qml)
  set_source_files_properties(qml/${f}.qml PROPERTIES QT_RESOURCE_ALIAS ${f}.qml)
endforeach()
set_source_files_properties(qml/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
set(LS_ICON ${PROJECT_SOURCE_DIR}/packaging/icons/io.github.ultiminium.Lightstop.svg)
set_source_files_properties(${LS_ICON} PROPERTIES QT_RESOURCE_ALIAS icons/io.github.ultiminium.Lightstop.svg)

qt_add_qml_module(lightstop-app
  URI Lightstop
  VERSION 1.0
  QML_FILES ${LS_QML_FILES}
  RESOURCES ${LS_ICON}
  SOURCES backend.hpp backend.cpp clips.hpp clips.cpp render.hpp render.cpp mpv_item.hpp mpv_item.cpp)

target_compile_definitions(lightstop-app PRIVATE
  LIGHTSTOP_VERSION="${PROJECT_VERSION}"
  LIGHTSTOP_BINDIR="${CMAKE_INSTALL_FULL_BINDIR}")
target_link_libraries(lightstop-app PRIVATE Qt6::Quick Qt6::QuickControls2 Qt6::Widgets Qt6::DBus Qt6::OpenGL PkgConfig::MPV PkgConfig::AV PkgConfig::SWS)

install(TARGETS lightstop-app RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES ${LS_ICON} DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
