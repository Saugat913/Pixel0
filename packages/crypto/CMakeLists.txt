add_library(pixelzero_crypto STATIC src/crypto.cpp)
target_include_directories(pixelzero_crypto PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(pixelzero_crypto PUBLIC pixelzero::foundation)
add_library(pixelzero::crypto ALIAS pixelzero_crypto)
