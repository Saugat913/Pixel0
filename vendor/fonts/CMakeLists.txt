add_library(pixelzero_vendor_fonts STATIC google_sans_embedded.cpp)
target_include_directories(pixelzero_vendor_fonts PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
add_library(pixelzero::vendor::fonts ALIAS pixelzero_vendor_fonts)
