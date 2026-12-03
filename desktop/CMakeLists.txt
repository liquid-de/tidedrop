add_library(tidedropcore STATIC
    src/crypto.cpp
    src/relay.cpp
    src/transfers.cpp
)
target_link_libraries(tidedropcore PUBLIC
    Qt6::Core Qt6::Network Qt6::WebSockets
    KF6::I18n
    PkgConfig::SODIUM
)
target_include_directories(tidedropcore PUBLIC src)

add_executable(tidedropd
    src/main.cpp
    src/daemon.cpp
    src/tray.cpp
)
target_link_libraries(tidedropd PRIVATE
    tidedropcore
    Qt6::Widgets Qt6::DBus
    KF6::CoreAddons KF6::ConfigCore KF6::GuiAddons KF6::Notifications KF6::StatusNotifierItem KF6::Prison
    Qt6Keychain::Qt6Keychain
)
target_compile_definitions(tidedropd PRIVATE TRANSLATION_DOMAIN="tidedrop")
install(TARGETS tidedropd ${KDE_INSTALL_TARGETS_DEFAULT_ARGS})

# Started at login, by D-Bus when the top bar or Liquid Settings asks for it, or from the menu.
install(FILES data/org.kde.tidedrop.desktop DESTINATION ${KDE_INSTALL_APPDIR})
install(FILES data/org.kde.tidedrop.desktop DESTINATION ${KDE_INSTALL_AUTOSTARTDIR})
configure_file(data/org.kde.tidedrop.service.in ${CMAKE_CURRENT_BINARY_DIR}/org.kde.tidedrop.service @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/org.kde.tidedrop.service DESTINATION ${KDE_INSTALL_DBUSSERVICEDIR})
install(FILES data/tidedropd.notifyrc DESTINATION ${KDE_INSTALL_KNOTIFYRCDIR})
install(FILES data/icons/tidedrop.svg data/icons/tidedrop-symbolic.svg data/icons/tidedrop-off-symbolic.svg
        DESTINATION ${KDE_INSTALL_ICONDIR}/hicolor/scalable/apps)

if(BUILD_TESTING)
    ecm_add_test(autotests/cryptotest.cpp TEST_NAME cryptotest LINK_LIBRARIES tidedropcore Qt6::Test)
    target_compile_definitions(cryptotest PRIVATE TEST_VECTORS="${PROJECT_SOURCE_DIR}/test-vectors.json")
endif()
