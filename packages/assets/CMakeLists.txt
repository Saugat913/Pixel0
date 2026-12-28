add_library(pixelzero_assets STATIC src/assets.cpp)
target_include_directories(pixelzero_assets PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(pixelzero_assets PUBLIC pixelzero::foundation pixelzero::vendor::stb)
add_library(pixelzero::assets ALIAS pixelzero_assets)
