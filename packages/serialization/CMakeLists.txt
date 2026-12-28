add_library(pixelzero_serialization STATIC src/serialization.cpp)
target_include_directories(pixelzero_serialization PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(pixelzero_serialization PUBLIC pixelzero::foundation)
add_library(pixelzero::serialization ALIAS pixelzero_serialization)
