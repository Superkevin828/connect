cmake_minimum_required(VERSION 3.21)

project(LinkDrop VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_INCLUDE_CURRENT_DIR ON)

include(GNUInstallDirs)

find_package(Qt6 6.4 REQUIRED COMPONENTS Core Network Gui Widgets DBus Test)
find_package(OpenSSL REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(AVAHI REQUIRED IMPORTED_TARGET avahi-client)

add_subdirectory(core)
add_subdirectory(pc-app)
add_subdirectory(phone-simulator)

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

install(TARGETS linkdrop-pc linkdrop-phone-simulator
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES pc-app/linkdrop.desktop
    DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES pc-app/icons/linkdrop.svg
    DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
