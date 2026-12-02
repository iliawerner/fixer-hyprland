cmake_minimum_required(VERSION 3.21)
project(fixer VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# The window is the only part that needs Qt Quick. -DFIXER_WINDOW=OFF builds
# the commands alone; `fixer open` then says that there is no window.
option(FIXER_WINDOW "Build the window program that fixer open starts" ON)

include(GNUInstallDirs)

# No Gui, Qml or Quick in the fixer binary: `fixer run` starts on every hotkey
# press, and each library it loads is time before the request goes out. The
# window is a program of its own, fixer-window, further down.
find_package(Qt6 REQUIRED COMPONENTS Core Network Test)

# libxkbcommon finds the keys that carry c and v whatever layouts are set up.
# Without it the ordinary key codes are used.
find_package(PkgConfig)
if(PkgConfig_FOUND)
  pkg_check_modules(XKBCOMMON IMPORTED_TARGET xkbcommon)
endif()

# FIXER_VERSION: -DFIXER_VERSION=<version> when a package names it, else from
# a fixer-<version> source directory (a release tarball), else `git describe`
# when the checkout has a tag to describe from, else the project's version
# marked as a development build.
if(NOT FIXER_VERSION)
  get_filename_component(fixer_source_name ${CMAKE_SOURCE_DIR} NAME)
  if(fixer_source_name MATCHES "^fixer-([0-9][0-9A-Za-z.+~-]*)$")
    set(FIXER_VERSION ${CMAKE_MATCH_1})
  else()
    find_package(Git QUIET)
    if(Git_FOUND)
      execute_process(
        COMMAND ${GIT_EXECUTABLE} describe --tags --dirty
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        OUTPUT_VARIABLE fixer_git_version
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
      string(REGEX REPLACE "^v" "" FIXER_VERSION "${fixer_git_version}")
    endif()
  endif()
endif()
if(NOT FIXER_VERSION)
  set(FIXER_VERSION "${PROJECT_VERSION}-dev")
endif()

# Where the window program is installed, as seen from the folder of the fixer
# binary: `fixer open` looks there (src/open.h).
set(fixer_window_dir "${CMAKE_INSTALL_LIBEXECDIR}/fixer")
file(RELATIVE_PATH fixer_window_relative_dir
  "${CMAKE_INSTALL_FULL_BINDIR}" "${CMAKE_INSTALL_FULL_LIBEXECDIR}/fixer")
# And the way back, for the window's `fixer retry`.
file(RELATIVE_PATH fixer_bin_relative_dir
  "${CMAKE_INSTALL_FULL_LIBEXECDIR}/fixer" "${CMAKE_INSTALL_FULL_BINDIR}")

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB fixer_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM fixer_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(fixer_core STATIC ${fixer_sources})
target_include_directories(fixer_core PUBLIC src)
target_link_libraries(fixer_core PUBLIC Qt6::Core Qt6::Network)
target_compile_options(fixer_core PUBLIC -Wall -Wextra)
target_compile_definitions(fixer_core PRIVATE FIXER_WINDOW_RELATIVE_DIR="${fixer_window_relative_dir}")
if(XKBCOMMON_FOUND)
  target_link_libraries(fixer_core PUBLIC PkgConfig::XKBCOMMON)
  target_compile_definitions(fixer_core PUBLIC FIXER_HAVE_XKBCOMMON)
endif()

add_executable(fixer src/main.cpp src/resources.qrc)
target_link_libraries(fixer PRIVATE fixer_core)
target_compile_definitions(fixer PRIVATE FIXER_VERSION="${FIXER_VERSION}")

enable_testing()

# One test program per tests/*_tests.cpp, so a new test file needs no line
# here either. They carry the resources for the translation catalogs.
file(GLOB fixer_test_sources CONFIGURE_DEPENDS tests/*_tests.cpp)
foreach(fixer_test_source ${fixer_test_sources})
  get_filename_component(fixer_test_name ${fixer_test_source} NAME_WE)
  add_executable(${fixer_test_name} ${fixer_test_source} src/resources.qrc)
  target_include_directories(${fixer_test_name} PRIVATE tests)
  target_link_libraries(${fixer_test_name} PRIVATE fixer_core Qt6::Test)
  add_test(NAME ${fixer_test_name} COMMAND ${fixer_test_name})
endforeach()

# The window: its C++ in a library the tests share, its QML compiled into the
# program. It links the core, so it reads history, settings and the key with
# the same code as the commands.
if(FIXER_WINDOW)
  find_package(Qt6 REQUIRED COMPONENTS Gui Qml Quick)

  file(GLOB fixer_window_sources CONFIGURE_DEPENDS src/window/*.cpp src/window/*.h)
  list(REMOVE_ITEM fixer_window_sources ${CMAKE_SOURCE_DIR}/src/window/main.cpp)
  add_library(fixer_window_core STATIC ${fixer_window_sources})
  target_include_directories(fixer_window_core PUBLIC src/window)
  target_link_libraries(fixer_window_core PUBLIC fixer_core Qt6::Gui Qt6::Qml Qt6::Quick)
  target_compile_definitions(fixer_window_core PRIVATE FIXER_BIN_RELATIVE_DIR="${fixer_bin_relative_dir}")

  add_executable(fixer-window src/window/main.cpp src/window/window.qrc src/resources.qrc)
  target_link_libraries(fixer-window PRIVATE fixer_window_core)
  target_compile_definitions(fixer-window PRIVATE FIXER_VERSION="${FIXER_VERSION}")

  # One test program per tests/window/*_tests.cpp. They load the real QML, so
  # they carry the window's resources too, and run offscreen (bin/test).
  file(GLOB fixer_window_test_sources CONFIGURE_DEPENDS tests/window/*_tests.cpp)
  foreach(fixer_test_source ${fixer_window_test_sources})
    get_filename_component(fixer_test_name ${fixer_test_source} NAME_WE)
    add_executable(${fixer_test_name} ${fixer_test_source} src/window/window.qrc src/resources.qrc)
    target_include_directories(${fixer_test_name} PRIVATE tests)
    target_link_libraries(${fixer_test_name} PRIVATE fixer_window_core Qt6::Test)
    # For the test that reads the window's sources to find every word it says.
    target_compile_definitions(${fixer_test_name} PRIVATE FIXER_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    add_test(NAME ${fixer_test_name} COMMAND ${fixer_test_name})
    # Offscreen, and without Qt's disk cache of compiled QML, which would land
    # in the home folder of whoever runs the tests.
    set_tests_properties(${fixer_test_name} PROPERTIES
      ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QML_DISABLE_DISK_CACHE=1")
  endforeach()
endif()

# The commands as a hotkey or a script runs them: the built binary, no display,
# stand-ins for the desktop's tools on PATH. Bare python3 on purpose: found when
# the tests run, so a missing one fails the run instead of skipping it. -B keeps
# Python from leaving a __pycache__ folder in the source tree.
add_test(NAME cli_tests
  COMMAND python3 -B -m unittest discover -s ${CMAKE_SOURCE_DIR}/tests -p "test_*.py")
set(fixer_cli_environment "FIXER=$<TARGET_FILE:fixer>")
if(FIXER_WINDOW)
  list(APPEND fixer_cli_environment "FIXER_WINDOW_PROGRAM=$<TARGET_FILE:fixer-window>")
endif()
set_tests_properties(cli_tests PROPERTIES ENVIRONMENT "${fixer_cli_environment}")

# `cmake --install build --prefix ~/.local` puts Fixer on PATH and in the app
# launcher before it is packaged; a package installs the same files under /usr.
install(TARGETS fixer RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/fixer)
if(FIXER_WINDOW)
  install(TARGETS fixer-window RUNTIME DESTINATION ${fixer_window_dir})
  install(FILES share/fixer.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
  install(FILES share/fixer.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
endif()
