add_library(pixelzero_networking STATIC src/networking.cpp)
target_include_directories(pixelzero_networking PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(pixelzero_networking PUBLIC pixelzero::foundation)
add_library(pixelzero::networking ALIAS pixelzero_networking)
