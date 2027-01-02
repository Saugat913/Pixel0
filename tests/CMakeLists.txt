add_executable(test_m1_foundation test_m1_foundation.cpp)
target_link_libraries(test_m1_foundation PRIVATE pixelzero::foundation)
add_test(NAME M1_FoundationCore COMMAND test_m1_foundation)

add_executable(test_m2_render_text test_m2_render_text.cpp)
target_link_libraries(test_m2_render_text PRIVATE pixelzero::foundation)
add_test(NAME M2_RenderTextGlass COMMAND test_m2_render_text)

add_executable(test_control_theme test_control_theme.cpp)
target_link_libraries(test_control_theme PRIVATE pixelzero::testing)
add_test(NAME ControlTheme COMMAND test_control_theme)

add_executable(test_m3_ui_layout_testing test_m3_ui_layout_testing.cpp)
target_link_libraries(test_m3_ui_layout_testing PRIVATE pixelzero::testing)
add_test(NAME M3_UiLayoutTesting COMMAND test_m3_ui_layout_testing)

add_executable(test_ui_components test_ui_components.cpp)
target_link_libraries(test_ui_components PRIVATE pixelzero::testing)
add_test(NAME UiComponents COMMAND test_ui_components)

add_executable(test_m4_native_connector test_m4_native_connector.cpp)
target_link_libraries(test_m4_native_connector PRIVATE pixelzero::native)
add_test(NAME M4_NativeConnector COMMAND test_m4_native_connector)

add_executable(test_m5_packages test_m5_packages.cpp)
target_link_libraries(test_m5_packages PRIVATE
  pixelzero::assets
  pixelzero::crypto
  pixelzero::localization
  pixelzero::networking
  pixelzero::serialization
  pixelzero::storage
)
add_test(NAME M5_OptInPackages COMMAND test_m5_packages)

add_executable(test_m7_desktop_platform test_m7_desktop_platform.cpp)
if(TARGET pixelzero::desktop_host)
  target_link_libraries(test_m7_desktop_platform PRIVATE pixelzero::desktop_host)
else()
  target_link_libraries(test_m7_desktop_platform PRIVATE pixelzero::foundation)
endif()
add_test(NAME M7_DesktopPlatform COMMAND test_m7_desktop_platform)

add_executable(test_host_coordinator test_host_coordinator.cpp)
target_link_libraries(test_host_coordinator PRIVATE pixelzero::foundation)
add_test(NAME HostCoordinator COMMAND test_host_coordinator)

add_executable(test_storage_transactions test_storage_transactions.cpp)
target_link_libraries(test_storage_transactions PRIVATE pixelzero::vendor::sqlite)
add_test(NAME StorageTransactions COMMAND test_storage_transactions)
