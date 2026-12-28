add_library(pixelzero_vendor_harfbuzz STATIC harfbuzz.cpp)
target_include_directories(pixelzero_vendor_harfbuzz PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(pixelzero_vendor_harfbuzz PUBLIC pixelzero::vendor::fonts)
add_library(pixelzero::vendor::harfbuzz ALIAS pixelzero_vendor_harfbuzz)
