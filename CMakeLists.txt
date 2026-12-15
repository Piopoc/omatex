cmake_minimum_required(VERSION 3.21)
project(omatex LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Widgets and PrintSupport are for the system print dialog, which is why the
# app runs a QApplication rather than a QGuiApplication.
find_package(Qt6 REQUIRED COMPONENTS
  Core Gui Concurrent Widgets PrintSupport Qml Quick QuickControls2 DBus Test GuiPrivate
  WebEngineQuick)
# md4c turns Markdown into HTML for the preview, with $…$ and $$…$$ as math.
find_package(md4c REQUIRED)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB omatex_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM omatex_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(omatex_core STATIC ${omatex_sources})
target_include_directories(omatex_core PUBLIC src)
target_link_libraries(omatex_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Concurrent Qt6::Widgets Qt6::PrintSupport
  Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::DBus md4c::md4c-html)
target_compile_options(omatex_core PUBLIC -Wall -Wextra)

# Only the app shows the preview, so only it pulls in the web engine; the
# tests render the preview's HTML without one.
add_executable(omatex src/main.cpp src/resources.qrc)
target_link_libraries(omatex PRIVATE omatex_core Qt6::WebEngineQuick)

# The tests read the QML they drive straight from src/.
enable_testing()
add_executable(omatex_tests tests/omatex_tests.cpp)
target_link_libraries(omatex_tests PRIVATE omatex_core Qt6::Test Qt6::GuiPrivate)
add_test(NAME omatex_tests COMMAND omatex_tests)
# An empty platform theme keeps tests independent of the host desktop theme.
set_tests_properties(omatex_tests PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORMTHEME=")
