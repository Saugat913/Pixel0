# ---------------------------------------------------------------------------
# AOT Vulkan GLSL -> SPIR-V compilation via glslc
# ---------------------------------------------------------------------------
find_program(PIXELZERO_GLSLC
  NAMES glslc glslc.exe
  HINTS
    "$ENV{VK_SDK_PATH}/Bin"
    "$ENV{VULKAN_SDK}/Bin"
    "C:/VulkanSDK/1.4.370.0/Bin"
)

set(_SHADER_OUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated_shaders")
file(MAKE_DIRECTORY "${_SHADER_OUT_DIR}")

set(_GENERATED_SHADER_HEADERS "")
if(PIXELZERO_GLSLC)
  message(STATUS "PixelZero: AOT SPIR-V shader compiler found: ${PIXELZERO_GLSLC}")
  set(_SHADERS
    "liquid_glass.vert:kLiquidGlassVertSpv"
    "liquid_glass.frag:kLiquidGlassFragSpv"
    "ui_quad.vert:kUiQuadVertSpv"
    "ui_quad.frag:kUiQuadFragSpv"
  )
  foreach(_entry IN LISTS _SHADERS)
    string(REPLACE ":" ";" _pair "${_entry}")
    list(GET _pair 0 _src_name)
    list(GET _pair 1 _arr_name)
    string(REPLACE "." "_" _stem "${_src_name}")
    set(_in_glsl "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${_src_name}")
    set(_out_spv "${_SHADER_OUT_DIR}/${_stem}.spv")
    set(_out_hpp "${_SHADER_OUT_DIR}/${_stem}_spv.hpp")

    add_custom_command(
      OUTPUT "${_out_spv}" "${_out_hpp}"
      COMMAND "${PIXELZERO_GLSLC}" -O "${_in_glsl}" -o "${_out_spv}"
      COMMAND "${CMAKE_COMMAND}"
              "-DINPUT_SPV=${_out_spv}"
              "-DOUTPUT_HPP=${_out_hpp}"
              "-DARRAY_NAME=${_arr_name}"
              -P "${CMAKE_CURRENT_SOURCE_DIR}/shaders/embed_spv.cmake"
      DEPENDS "${_in_glsl}" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/embed_spv.cmake"
      COMMENT "Compiling SPIR-V shader ${_src_name} -> ${_stem}_spv.hpp"
      VERBATIM
    )
    list(APPEND _GENERATED_SHADER_HEADERS "${_out_hpp}")
  endforeach()
endif()

# ---------------------------------------------------------------------------
# AOT Metal MSL -> .air -> .metallib compilation via xcrun metal (Apple)
# Eliminates runtime newLibraryWithSource: startup cost (10-40ms)
# ---------------------------------------------------------------------------
if(APPLE)
  find_program(PIXELZERO_XCRUN NAMES xcrun)
  if(PIXELZERO_XCRUN)
    if(IOS)
      if(CMAKE_OSX_SYSROOT MATCHES "iphonesimulator")
        set(_MTL_SDK "iphonesimulator")
      else()
        set(_MTL_SDK "iphoneos")
      endif()
    else()
      set(_MTL_SDK "macosx")
    endif()
    set(_in_msl "${CMAKE_CURRENT_SOURCE_DIR}/shaders/pixelzero_ui.metal")
    set(_out_air "${_SHADER_OUT_DIR}/pixelzero_ui.air")
    set(_out_metallib "${_SHADER_OUT_DIR}/pixelzero_ui.metallib")
    set(_out_metallib_hpp "${_SHADER_OUT_DIR}/pixelzero_metallib.hpp")

    add_custom_command(
      OUTPUT "${_out_air}" "${_out_metallib}" "${_out_metallib_hpp}"
      COMMAND "${PIXELZERO_XCRUN}" -sdk "${_MTL_SDK}" metal -O2 -c "${_in_msl}" -o "${_out_air}"
      COMMAND "${PIXELZERO_XCRUN}" -sdk "${_MTL_SDK}" metallib "${_out_air}" -o "${_out_metallib}"
      COMMAND "${CMAKE_COMMAND}"
              "-DINPUT_BIN=${_out_metallib}"
              "-DOUTPUT_HPP=${_out_metallib_hpp}"
              "-DARRAY_NAME=kPixelZeroMetalLib"
              -P "${CMAKE_CURRENT_SOURCE_DIR}/shaders/embed_bytes.cmake"
      DEPENDS "${_in_msl}" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/embed_bytes.cmake"
      COMMENT "Compiling AOT Metal library pixelzero_ui.metal -> pixelzero_metallib.hpp (${_MTL_SDK})"
      VERBATIM
    )
    list(APPEND _GENERATED_SHADER_HEADERS "${_out_metallib_hpp}")
    set(PIXELZERO_HAS_AOT_METALLIB_FOUND ON)
  endif()
endif()

if(_GENERATED_SHADER_HEADERS)
  add_custom_target(pixelzero_shaders DEPENDS ${_GENERATED_SHADER_HEADERS})
endif()

add_library(pixelzero_foundation STATIC
  src/app.cpp
  src/runtime.cpp
  src/router.cpp
  src/platform/desktop_platform.cpp
  src/platform/host_coordinator.cpp
  src/platform/native_modules.cpp
  src/render/pipeline_precompile.cpp
  src/render/threaded_renderer.cpp
  src/render/vulkan_common.cpp
  src/render/text_engine.cpp
  src/ui/pipeline.cpp
  ${_GENERATED_SHADER_HEADERS}
)

target_include_directories(pixelzero_foundation PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${_SHADER_OUT_DIR}"
)

if(PIXELZERO_GLSLC)
  target_compile_definitions(pixelzero_foundation PUBLIC PIXELZERO_HAS_AOT_SPIRV=1)
endif()
if(PIXELZERO_HAS_AOT_METALLIB_FOUND)
  target_compile_definitions(pixelzero_foundation PUBLIC PIXELZERO_HAS_AOT_METALLIB=1)
endif()

target_link_libraries(pixelzero_foundation PUBLIC
  pixelzero_compile_options
  pixelzero::vendor::freetype
  pixelzero::vendor::harfbuzz
  pixelzero::vendor::stb
  pixelzero::vendor::lucide
  pixelzero::vendor::fonts
)
if(WIN32)
  target_link_libraries(pixelzero_foundation PUBLIC ws2_32 shell32 iphlpapi)
endif()

add_library(pixelzero::foundation ALIAS pixelzero_foundation)

# SDK-owned Android Native Host (OBJECT library so ANativeActivity_onCreate is always exported!)
if(ANDROID)
  find_library(PIXELZERO_VULKAN_LIB vulkan REQUIRED)
  add_library(pixelzero_android_host OBJECT
    src/platform/android_host.cpp
    src/render/vulkan_android_gpu.cpp
  )
  target_include_directories(pixelzero_android_host PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/render"
    "${CMAKE_CURRENT_SOURCE_DIR}/../testing/include"
    "${_SHADER_OUT_DIR}"
  )
  if(PIXELZERO_GLSLC)
    target_compile_definitions(pixelzero_android_host PRIVATE PIXELZERO_HAS_AOT_SPIRV=1)
    add_dependencies(pixelzero_android_host pixelzero_shaders)
  endif()
  target_link_libraries(pixelzero_android_host PRIVATE
    pixelzero_compile_options
    pixelzero::vendor::freetype
    pixelzero::vendor::harfbuzz
    pixelzero::vendor::lucide
    ${PIXELZERO_VULKAN_LIB}
  )
  add_library(pixelzero_android_host_iface INTERFACE)
  target_sources(pixelzero_android_host_iface INTERFACE $<TARGET_OBJECTS:pixelzero_android_host>)
  target_link_libraries(pixelzero_android_host_iface INTERFACE
    pixelzero::foundation
    pixelzero::testing
    ${PIXELZERO_VULKAN_LIB}
    android
    log
  )
  add_library(pixelzero::android_host ALIAS pixelzero_android_host_iface)
endif()

# ---------------------------------------------------------------------------
# Desktop Host (Windows Vulkan / Linux Vulkan / macOS Metal via GLFW)
# Compiled ONLY on desktop targets; Android & iOS never compile or link GLFW!
# ---------------------------------------------------------------------------
if(NOT ANDROID AND NOT IOS)
  option(PIXELZERO_ENABLE_DESKTOP_GLFW "Build GLFW desktop windowing backend on Windows/Linux/macOS" ON)

  if(PIXELZERO_ENABLE_DESKTOP_GLFW)
    find_package(glfw3 QUIET)
    if(NOT TARGET glfw)
      include(FetchContent)
      set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
      set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
      set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
      set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
      FetchContent_Declare(
        glfw
        GIT_REPOSITORY https://github.com/glfw/glfw.git
        GIT_TAG 3.4
        GIT_SHALLOW TRUE
      )
      FetchContent_MakeAvailable(glfw)
    endif()

    set(_PZ_DESKTOP_SRCS
      src/platform/glfw_desktop_platform.cpp
    )
    set(_PZ_DESKTOP_DEFS PIXELZERO_HAS_GLFW=1)
    set(_PZ_DESKTOP_LIBS glfw pixelzero::foundation pixelzero::vendor::fonts)

    if(WIN32)
      find_package(Vulkan QUIET)
      list(APPEND _PZ_DESKTOP_SRCS src/platform/desktop_win32_ext.cpp)
      list(APPEND _PZ_DESKTOP_LIBS dwmapi winhttp mfplat mfreadwrite mfuuid winmm ole32 uuid windowscodecs crypt32 comdlg32 shell32)
      if(Vulkan_FOUND)
        list(APPEND _PZ_DESKTOP_SRCS src/render/vulkan_desktop_gpu.cpp)
        list(APPEND _PZ_DESKTOP_DEFS PIXELZERO_DESKTOP_VULKAN=1)
        list(APPEND _PZ_DESKTOP_LIBS Vulkan::Vulkan)
      endif()
    elseif(APPLE)
      enable_language(OBJCXX)
      list(APPEND _PZ_DESKTOP_SRCS
        src/platform/desktop_macos_ext.mm
        src/render/metal_desktop_gpu.mm
      )
      set_source_files_properties(
        src/platform/desktop_macos_ext.mm
        src/render/metal_desktop_gpu.mm
        PROPERTIES COMPILE_FLAGS "-fobjc-arc"
      )
      list(APPEND _PZ_DESKTOP_DEFS PIXELZERO_DESKTOP_METAL=1)
      list(APPEND _PZ_DESKTOP_LIBS
        "-framework Cocoa"
        "-framework Metal"
        "-framework QuartzCore"
        "-framework IOKit"
        "-framework CoreVideo"
        "-framework ImageIO"
        "-framework AVFoundation"
        "-framework CoreMedia"
      )
    elseif(UNIX)
      find_package(Vulkan QUIET)
      list(APPEND _PZ_DESKTOP_SRCS src/platform/desktop_linux_ext.cpp)
      if(GLFW_BUILD_WAYLAND)
        list(APPEND _PZ_DESKTOP_DEFS PIXELZERO_LINUX_WAYLAND=1)
      endif()
      if(GLFW_BUILD_X11)
        list(APPEND _PZ_DESKTOP_DEFS PIXELZERO_LINUX_X11=1)
      endif()
      list(APPEND _PZ_DESKTOP_LIBS pthread m dl)
      find_package(PkgConfig QUIET)
      if(PkgConfig_FOUND)
        pkg_check_modules(PZ_FFMPEG QUIET libavformat libavcodec libswresample libavutil)
        if(PZ_FFMPEG_FOUND)
          list(APPEND _PZ_DESKTOP_DEFS PIXELZERO_LINUX_LIBAV=1)
          list(APPEND _PZ_DESKTOP_LIBS ${PZ_FFMPEG_LIBRARIES})
        endif()
      endif()
      if(Vulkan_FOUND)
        list(APPEND _PZ_DESKTOP_SRCS src/render/vulkan_desktop_gpu.cpp)
        list(APPEND _PZ_DESKTOP_DEFS PIXELZERO_DESKTOP_VULKAN=1)
        list(APPEND _PZ_DESKTOP_LIBS Vulkan::Vulkan)
      endif()
    endif()

    add_library(pixelzero_desktop_host OBJECT ${_PZ_DESKTOP_SRCS})
    target_include_directories(pixelzero_desktop_host PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/include"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../vendor/miniaudio"
      "${_SHADER_OUT_DIR}"
    )
    target_compile_definitions(pixelzero_desktop_host PUBLIC ${_PZ_DESKTOP_DEFS})
    if(PIXELZERO_GLSLC)
      target_compile_definitions(pixelzero_desktop_host PRIVATE PIXELZERO_HAS_AOT_SPIRV=1)
      add_dependencies(pixelzero_desktop_host pixelzero_shaders)
    endif()
    target_link_libraries(pixelzero_desktop_host PRIVATE pixelzero_compile_options ${_PZ_DESKTOP_LIBS})

    add_library(pixelzero_desktop_host_iface INTERFACE)
    target_sources(pixelzero_desktop_host_iface INTERFACE $<TARGET_OBJECTS:pixelzero_desktop_host>)
    target_compile_definitions(pixelzero_desktop_host_iface INTERFACE ${_PZ_DESKTOP_DEFS})
    target_link_libraries(pixelzero_desktop_host_iface INTERFACE ${_PZ_DESKTOP_LIBS})
    add_library(pixelzero::desktop_host ALIAS pixelzero_desktop_host_iface)
  endif()
endif()
