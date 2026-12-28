add_library(pixelzero_native STATIC
  src/native.cpp
)

target_include_directories(pixelzero_native PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(pixelzero_native PUBLIC
  pixelzero::foundation
)

add_library(pixelzero::native ALIAS pixelzero_native)
