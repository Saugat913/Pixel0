add_library(pixelzero_vendor_sqlite STATIC sqlite3.cpp)
target_include_directories(pixelzero_vendor_sqlite PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
add_library(pixelzero::vendor::sqlite ALIAS pixelzero_vendor_sqlite)
