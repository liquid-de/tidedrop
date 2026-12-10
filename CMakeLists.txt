# TideDrop's desktop side: the tidedropd daemon and the "Send to TideDrop" file manager action.
# The relay (server/) and the web app (web/) are Node and plain files; see README.md.
cmake_minimum_required(VERSION 3.25)

# The version every build reports (About, --version, the Windows file properties and installer).
# This default is for builds from a branch; release builds pass the tag's version, as in
# -DTIDEDROP_VERSION=0.2.0 for the tag v0.2.0.
set(TIDEDROP_VERSION "0.1.0" CACHE STRING "Version of the build, as X.Y.Z")
if(NOT TIDEDROP_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
    message(FATAL_ERROR "TIDEDROP_VERSION must look like 1.2.3, not \"${TIDEDROP_VERSION}\"")
endif()
project(tidedrop VERSION ${TIDEDROP_VERSION} LANGUAGES CXX)
# The server a computer that isn't set up offers when pairing with a phone (Pair with Phone in
# its setup). Empty: it asks for one.
set(TIDEDROP_DEFAULT_SERVER "https://tidedrop.marakusa.me" CACHE STRING "Server offered by default when pairing with a phone")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

# On Linux tidedropd is a KDE program: KDE Frameworks for config, notifications, the tray icon
# and the QR code, and D-Bus for the Liquid Shell top bar and Liquid Settings. Without KDE (the
# Windows build) it needs only Qt, libsodium and libqrencode.
if(WIN32)
    set(_kde_default OFF)
else()
    set(_kde_default ON)
endif()
option(TIDEDROP_KDE "Build tidedropd with KDE Frameworks and D-Bus" ${_kde_default})

find_package(PkgConfig REQUIRED)
pkg_check_modules(SODIUM REQUIRED IMPORTED_TARGET libsodium>=1.0.18)

if(TIDEDROP_KDE)
    find_package(ECM 6.0 REQUIRED NO_MODULE)
    list(APPEND CMAKE_MODULE_PATH ${ECM_MODULE_PATH})
    include(KDEInstallDirs)
    include(KDECMakeSettings)
    include(KDECompilerSettings NO_POLICY_SCOPE)
    include(ECMAddTests)

    find_package(Qt6 6.7 REQUIRED COMPONENTS Core Gui Widgets Network WebSockets DBus Test)
    find_package(KF6 6.0 REQUIRED COMPONENTS CoreAddons Config I18n GuiAddons Notifications StatusNotifierItem Prison)
    find_package(Qt6Keychain REQUIRED)
    # Only to ask the compositor whether KSystemClipboard can work, or wl-clipboard must.
    pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
else()
    include(GNUInstallDirs)
    include(CTest)

    find_package(Qt6 6.7 REQUIRED COMPONENTS Core Gui Widgets Network WebSockets Svg Test)
    if(NOT WIN32)
        # Windows keeps the keys in the Credential Manager itself.
        find_package(Qt6Keychain REQUIRED)
    endif()
    pkg_check_modules(QRENCODE REQUIRED IMPORTED_TARGET libqrencode)

    # The same strictness KDECompilerSettings gives the KDE build, so code works in both.
    add_compile_definitions(QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII QT_NO_CAST_TO_ASCII QT_NO_URL_CAST_FROM_STRING
                            QT_NO_CAST_FROM_BYTEARRAY QT_USE_QSTRINGBUILDER)
    if(WIN32)
        add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    endif()
endif()

add_subdirectory(desktop)

if(TIDEDROP_KDE)
    # "Send to TideDrop" in Dolphin, Scouter and other apps that show KDE service menus.
    install(PROGRAMS servicemenu/tidedrop-send.desktop DESTINATION ${KDE_INSTALL_DATADIR}/kio/servicemenus)
endif()
