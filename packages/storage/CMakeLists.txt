add_library(pixelzero_storage STATIC src/storage.cpp)
target_include_directories(pixelzero_storage PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(pixelzero_storage PUBLIC pixelzero::foundation pixelzero::crypto pixelzero::vendor::sqlite)
add_library(pixelzero::storage ALIAS pixelzero_storage)
