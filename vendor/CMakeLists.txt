# Vendored dependencies (zero external fetches)

add_library(pixelzero_vendor_stb INTERFACE)
target_include_directories(pixelzero_vendor_stb INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/stb")
add_library(pixelzero::vendor::stb ALIAS pixelzero_vendor_stb)

add_library(pixelzero_vendor_lucide INTERFACE)
target_include_directories(pixelzero_vendor_lucide INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/lucide")
add_library(pixelzero::vendor::lucide ALIAS pixelzero_vendor_lucide)

add_subdirectory(fonts)
add_subdirectory(freetype)
add_subdirectory(harfbuzz)
add_subdirectory(sqlite)
