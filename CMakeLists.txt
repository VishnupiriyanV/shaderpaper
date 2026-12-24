cmake_minimum_required(VERSION 3.21)
project(shaderpaper VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB shaderpaper_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM shaderpaper_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(shaderpaper_core STATIC ${shaderpaper_sources})
target_include_directories(shaderpaper_core PUBLIC src)
target_link_libraries(shaderpaper_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2)
target_compile_options(shaderpaper_core PUBLIC -Wall -Wextra)

add_executable(shaderpaper src/main.cpp src/resources.qrc)
target_link_libraries(shaderpaper PRIVATE shaderpaper_core)

if(WIN32)
  enable_language(RC)
  set_target_properties(shaderpaper PROPERTIES WIN32_EXECUTABLE ON)
  target_sources(shaderpaper PRIVATE windows/shaderpaper.rc)

  # The wallpaper itself: a window behind the desktop icons, drawn by ANGLE.
  add_executable(shaderpaper-render WIN32 render/windows.cpp render/shader.cpp render/shader.h windows/shaderpaper.rc)
  target_compile_definitions(shaderpaper-render PRIVATE UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
  target_include_directories(shaderpaper-render PRIVATE ${ANGLE_ROOT}/include)
  target_link_libraries(shaderpaper-render PRIVATE Qt6::Core ${ANGLE_ROOT}/lib/libEGL.a ${ANGLE_ROOT}/lib/libGLESv2.a
    dwmapi wtsapi32 shell32 advapi32 user32)
  target_compile_options(shaderpaper-render PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra>)

  add_executable(shaderpaper-battery render/battery_windows.cpp windows/shaderpaper.rc)
  target_compile_definitions(shaderpaper-battery PRIVATE UNICODE NOMINMAX _WIN32_WINNT=0x0A00)
  target_compile_options(shaderpaper-battery PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra>)
  target_link_libraries(shaderpaper-battery PRIVATE powrprof -static)
  # bin/build-windows gathers these and what they need into a zip.
  return()
endif()

find_package(Qt6 REQUIRED COMPONENTS Test)

# The wallpaper itself: a small Wayland client, apart from the app.
find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND REQUIRED IMPORTED_TARGET wayland-client wayland-egl egl glesv2)
pkg_get_variable(WAYLAND_PROTOCOLS wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
set(protocol_sources)
function(protocol name xml)
  add_custom_command(OUTPUT ${name}-protocol.c COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${name}-protocol.c DEPENDS ${xml})
  add_custom_command(OUTPUT ${name}-client-protocol.h
    COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${name}-client-protocol.h DEPENDS ${xml})
  set(protocol_sources ${protocol_sources} ${name}-protocol.c ${name}-client-protocol.h PARENT_SCOPE)
endfunction()
protocol(viewporter ${WAYLAND_PROTOCOLS}/stable/viewporter/viewporter.xml)
# The layer shell's popups refer to xdg-shell.
protocol(xdg-shell ${WAYLAND_PROTOCOLS}/stable/xdg-shell/xdg-shell.xml)
protocol(wlr-layer-shell ${CMAKE_SOURCE_DIR}/protocol/wlr-layer-shell-unstable-v1.xml)
add_executable(shaderpaper-render render/wayland.cpp render/shader.cpp render/shader.h ${protocol_sources})
target_include_directories(shaderpaper-render PRIVATE ${CMAKE_BINARY_DIR})
target_link_libraries(shaderpaper-render PRIVATE Qt6::Core PkgConfig::WAYLAND)
target_compile_options(shaderpaper-render PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra>)

# The tests load the real Main.qml, so they carry the resources too.
enable_testing()
add_executable(shaderpaper_tests tests/shaderpaper_tests.cpp render/shader.cpp src/resources.qrc)
target_link_libraries(shaderpaper_tests PRIVATE shaderpaper_core Qt6::Test PkgConfig::WAYLAND)
add_test(NAME shaderpaper_tests COMMAND shaderpaper_tests)
set_tests_properties(shaderpaper_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# The renderer compiles real shaders, in software where there is no GPU.
add_test(NAME renderer COMMAND ${CMAKE_SOURCE_DIR}/tests/renderer.sh $<TARGET_FILE:shaderpaper-render>)

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(PROGRAMS bin/shaderpaper-battery DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS shaderpaper shaderpaper-render RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES share/shaderpaper.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/shaderpaper.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/shaderpaper)
