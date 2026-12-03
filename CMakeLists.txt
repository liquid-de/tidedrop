# TideDrop's desktop side: the tidedropd daemon and the "Send to TideDrop" file manager action.
# The relay (server/) and the web app (web/) are Node and plain files; see README.md.
cmake_minimum_required(VERSION 3.25)
project(tidedrop VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(ECM 6.0 REQUIRED NO_MODULE)
list(APPEND CMAKE_MODULE_PATH ${ECM_MODULE_PATH})
include(KDEInstallDirs)
include(KDECMakeSettings)
include(KDECompilerSettings NO_POLICY_SCOPE)
include(ECMAddTests)

find_package(Qt6 6.7 REQUIRED COMPONENTS Core Gui Widgets Network WebSockets DBus Test)
find_package(KF6 6.0 REQUIRED COMPONENTS CoreAddons Config I18n GuiAddons Notifications StatusNotifierItem Prison)
find_package(Qt6Keychain REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SODIUM REQUIRED IMPORTED_TARGET libsodium>=1.0.18)

add_subdirectory(desktop)

# "Send to TideDrop" in Dolphin, Scouter and other apps that show KDE service menus.
install(PROGRAMS servicemenu/tidedrop-send.desktop DESTINATION ${KDE_INSTALL_DATADIR}/kio/servicemenus)
