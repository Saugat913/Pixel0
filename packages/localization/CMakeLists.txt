add_library(pixelzero_localization STATIC src/localization.cpp)
target_include_directories(pixelzero_localization PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(pixelzero_localization PUBLIC pixelzero::foundation)
add_library(pixelzero::localization ALIAS pixelzero_localization)
