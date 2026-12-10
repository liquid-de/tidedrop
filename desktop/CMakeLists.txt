add_library(tidedropcore STATIC
    src/crypto.cpp
    src/filenames.cpp
    src/relay.cpp
    src/transfers.cpp
)
target_link_libraries(tidedropcore PUBLIC
    Qt6::Core Qt6::Network Qt6::WebSockets
    PkgConfig::SODIUM
)
target_include_directories(tidedropcore PUBLIC src)

add_executable(tidedropd
    src/main.cpp
    src/clipboard.cpp
    src/daemon.cpp
    src/qr.cpp
    src/secrets.cpp
    src/settings.cpp
    src/tray.cpp
)
target_link_libraries(tidedropd PRIVATE tidedropcore Qt6::Widgets)
configure_file(src/version.h.in ${CMAKE_CURRENT_BINARY_DIR}/version.h @ONLY)
target_include_directories(tidedropd PRIVATE ${CMAKE_CURRENT_BINARY_DIR})

if(TIDEDROP_KDE)
    target_compile_definitions(tidedropcore PUBLIC TIDEDROP_KDE=1)
    target_link_libraries(tidedropcore PUBLIC KF6::I18n)
    target_link_libraries(tidedropd PRIVATE
        Qt6::DBus
        KF6::CoreAddons KF6::ConfigCore KF6::GuiAddons KF6::Notifications KF6::StatusNotifierItem KF6::Prison
        Qt6Keychain::Qt6Keychain
    )
    # The wl-clipboard fallback, for Wayland compositors without data-control.
    target_sources(tidedropd PRIVATE src/wlclipboard.cpp)
    target_link_libraries(tidedropd PRIVATE PkgConfig::WAYLAND_CLIENT)
    target_compile_definitions(tidedropd PRIVATE TRANSLATION_DOMAIN="tidedrop")
    install(TARGETS tidedropd ${KDE_INSTALL_TARGETS_DEFAULT_ARGS})

    # Runs as the systemd user service tidedrop.service, which starts it again if it dies. Started
    # at login, from the menu or by "Send to TideDrop" (tidedropd hands over to the service), or by
    # D-Bus when the top bar or Liquid Settings asks for it.
    install(FILES data/org.kde.tidedrop.desktop DESTINATION ${KDE_INSTALL_APPDIR})
    install(FILES data/org.kde.tidedrop.desktop DESTINATION ${KDE_INSTALL_AUTOSTARTDIR})
    configure_file(data/org.kde.tidedrop.service.in ${CMAKE_CURRENT_BINARY_DIR}/org.kde.tidedrop.service @ONLY)
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/org.kde.tidedrop.service DESTINATION ${KDE_INSTALL_DBUSSERVICEDIR})
    configure_file(data/tidedrop.service.in ${CMAKE_CURRENT_BINARY_DIR}/tidedrop.service @ONLY)
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/tidedrop.service DESTINATION ${KDE_INSTALL_SYSTEMDUSERUNITDIR})
    install(FILES data/tidedropd.notifyrc DESTINATION ${KDE_INSTALL_KNOTIFYRCDIR})
    install(FILES data/icons/tidedrop.svg data/icons/tidedrop-symbolic.svg data/icons/tidedrop-off-symbolic.svg
            DESTINATION ${KDE_INSTALL_ICONDIR}/hicolor/scalable/apps)
else()
    target_compile_definitions(tidedropcore PUBLIC TIDEDROP_KDE=0)
    # Without KDE: one running copy through a local socket instead of D-Bus, and the icons built in.
    target_sources(tidedropd PRIVATE src/icons.cpp src/instance.cpp)
    target_link_libraries(tidedropd PRIVATE Qt6::Svg PkgConfig::QRENCODE)
    qt_add_resources(tidedropd icons PREFIX /icons BASE data/icons
                     FILES data/icons/tidedrop.svg)
    if(WIN32)
        # No console window; the icon and version for Explorer; the Credential Manager.
        set_target_properties(tidedropd PROPERTIES WIN32_EXECUTABLE ON)
        configure_file(data/windows/tidedropd.rc.in ${CMAKE_CURRENT_BINARY_DIR}/tidedropd.rc @ONLY)
        target_sources(tidedropd PRIVATE src/winshell.cpp ${CMAKE_CURRENT_BINARY_DIR}/tidedropd.rc)
        target_link_libraries(tidedropd PRIVATE advapi32)
    else()
        target_link_libraries(tidedropd PRIVATE Qt6Keychain::Qt6Keychain)
    endif()
    install(TARGETS tidedropd RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

if(BUILD_TESTING)
    if(TIDEDROP_KDE)
        ecm_add_test(autotests/cryptotest.cpp TEST_NAME cryptotest LINK_LIBRARIES tidedropcore Qt6::Test)
        ecm_add_test(autotests/filenamestest.cpp TEST_NAME filenamestest LINK_LIBRARIES tidedropcore Qt6::Test)
    else()
        foreach(test cryptotest filenamestest)
            add_executable(${test} autotests/${test}.cpp)
            target_link_libraries(${test} PRIVATE tidedropcore Qt6::Test)
            add_test(NAME ${test} COMMAND ${test})
        endforeach()
    endif()
    target_compile_definitions(cryptotest PRIVATE TEST_VECTORS="${PROJECT_SOURCE_DIR}/test-vectors.json")
endif()
