add_executable(pixelzero
  src/main.cpp
)

target_link_libraries(pixelzero PRIVATE
  pixelzero_compile_options
  pixelzero::serialization
)

set_target_properties(pixelzero PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
