# Standalone opt-in test. Configure this directory with the same Windows Qt kit as the client.
# cmake -S tests/windows/clipboard -B build/clipboard -A x64 -DCMAKE_PREFIX_PATH=<Qt-kit>
# cmake --build build/clipboard --config Release
# ctest --test-dir build/clipboard -C Release --output-on-failure
cmake_minimum_required(VERSION 3.25)
project(RemoteXClipboardTest LANGUAGES CXX)
if(NOT WIN32)
  message(FATAL_ERROR "This test requires an isolated Windows window station")
endif()
find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Widgets)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
if(MSVC)
  add_compile_options(/utf-8)
endif()

add_executable(isoclip isoclip.cpp guard.h)
target_link_libraries(isoclip PRIVATE user32 bcrypt)
if(MINGW)
  target_link_options(isoclip PRIVATE -municode)
endif()

set(client "${CMAKE_CURRENT_SOURCE_DIR}/../../../client")
add_executable(testclip testclip.cpp guard.h "${client}/textclipboard.cpp")
target_include_directories(testclip PRIVATE "${client}")
target_link_libraries(testclip PRIVATE Qt6::Core Qt6::Widgets user32)

enable_testing()
add_test(NAME isolated_clipboard COMMAND isoclip "$<TARGET_FILE:testclip>" --delayed)
set_tests_properties(isolated_clipboard PROPERTIES
  TIMEOUT 30
  ENVIRONMENT "QT_QPA_PLATFORM=windows;QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::QWindowsIntegrationPlugin>"
  ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
