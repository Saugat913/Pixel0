add_library(pixelzero_vendor_freetype STATIC freetype.cpp)
target_include_directories(pixelzero_vendor_freetype PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(pixelzero_vendor_freetype PUBLIC pixelzero::vendor::fonts)
add_library(pixelzero::vendor::freetype ALIAS pixelzero_vendor_freetype)
