add_library(pixelzero_testing STATIC
  src/software_renderer.cpp
)

target_include_directories(pixelzero_testing PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(pixelzero_testing PUBLIC
  pixelzero::foundation
)

add_library(pixelzero::testing ALIAS pixelzero_testing)
