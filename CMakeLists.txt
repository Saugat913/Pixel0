cmake_minimum_required(VERSION 3.28)

project(pixelzero VERSION 1.0.0 LANGUAGES C CXX)

# ---------------------------------------------------------------------------
# Strict Clang Compiler Enforcement (SRS 1.1 & 2.2)
# ---------------------------------------------------------------------------
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  message(FATAL_ERROR
    "PixelZero requires Clang/clang++ (21-23). Detected: '${CMAKE_CXX_COMPILER_ID}'. "
    "GCC and MSVC are strictly rejected. Pass -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++."
  )
endif()

if(CMAKE_CXX_COMPILER_VERSION VERSION_LESS "21.0")
  message(WARNING
    "PixelZero recommends Clang 21-23. Detected Clang ${CMAKE_CXX_COMPILER_VERSION}."
  )
endif()

# ---------------------------------------------------------------------------
# Standard & Global Flags
# ---------------------------------------------------------------------------
option(PIXELZERO_USE_CPP20_FALLBACK "Fallback to C++20 if pinned SDK libc++ requires it" OFF)
if(PIXELZERO_USE_CPP20_FALLBACK)
  set(CMAKE_CXX_STANDARD 20)
else()
  set(CMAKE_CXX_STANDARD 23)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ---------------------------------------------------------------------------
# Dev-Only Fragment Hot Reload (strictly OFF for Release)
# ---------------------------------------------------------------------------
if(CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_BUILD_TYPE STREQUAL "MinSizeRel")
  set(PIXELZERO_DEV_HOT_RELOAD OFF CACHE BOOL "Dev-only fragment hot reload (disabled in Release)" FORCE)
else()
  option(PIXELZERO_DEV_HOT_RELOAD "Enable dev-only fragment hot reload" ON)
endif()

option(PIXELZERO_BUILD_TESTS "Build PixelZero unit and integration test suites" ON)
option(PIXELZERO_BUILD_CLI "Build the pixelzero CLI tool" ON)

add_library(pixelzero_compile_options INTERFACE)
target_compile_options(pixelzero_compile_options INTERFACE
  -Wall -Wextra -Wpedantic
  -Wno-missing-field-initializers
)
if(PIXELZERO_DEV_HOT_RELOAD)
  target_compile_definitions(pixelzero_compile_options INTERFACE PIXELZERO_DEV_HOT_RELOAD=1)
else()
  target_compile_definitions(pixelzero_compile_options INTERFACE PIXELZERO_DEV_HOT_RELOAD=0)
endif()

# ---------------------------------------------------------------------------
# Vendored Dependencies (Zero External Fetches)
# ---------------------------------------------------------------------------
add_subdirectory(vendor)

# ---------------------------------------------------------------------------
# Core & Opt-In Modular Packages (added as each milestone lands)
# ---------------------------------------------------------------------------
foreach(_pkg foundation assets crypto localization native networking serialization storage testing)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/packages/${_pkg}/CMakeLists.txt")
    add_subdirectory("packages/${_pkg}")
  endif()
endforeach()

# ---------------------------------------------------------------------------
# Developer-Facing App Target Helper (zero platform boilerplate in user apps!)
# ---------------------------------------------------------------------------
function(pixelzero_add_app target_name)
  cmake_parse_arguments(PZ "" "" "SOURCES;PACKAGES" ${ARGN})

  # Parse app.toml [app] metadata (name, version, build) so version & output naming stay synced across platforms
  set(_PZ_APP_TITLE "${target_name}")
  set(_PZ_APP_VERSION "1.0.0")
  set(_PZ_APP_BUILD "1")
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/app.toml")
    file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/app.toml" _TOML_LINES)
    set(_IN_APP OFF)
    foreach(_ln IN LISTS _TOML_LINES)
      string(STRIP "${_ln}" _s)
      if(_s MATCHES "^\\[app\\]$")
        set(_IN_APP ON)
      elseif(_s MATCHES "^\\[")
        set(_IN_APP OFF)
      elseif(_IN_APP)
        if(_s MATCHES "^name[ \t]*=[ \t]*\"([^\"]+)\"")
          set(_PZ_APP_TITLE "${CMAKE_MATCH_1}")
        elseif(_s MATCHES "^version[ \t]*=[ \t]*\"([^\"]+)\"")
          set(_PZ_APP_VERSION "${CMAKE_MATCH_1}")
        elseif(_s MATCHES "^build[ \t]*=[ \t]*([0-9]+)")
          set(_PZ_APP_BUILD "${CMAKE_MATCH_1}")
        endif()
      endif()
    endforeach()
  endif()
  string(REGEX REPLACE "[^A-Za-z0-9_.-]" "_" _PZ_SAFE_TITLE "${_PZ_APP_TITLE}")

  if(ANDROID)
    add_library(${target_name} SHARED ${PZ_SOURCES})
    target_link_libraries(${target_name} PRIVATE pixelzero::android_host ${PZ_PACKAGES})
  elseif(IOS)
    add_executable(${target_name} ${PZ_SOURCES})
    target_link_libraries(${target_name} PRIVATE pixelzero::foundation ${PZ_PACKAGES})
  else()
    set(_PZ_EXTRA_SRCS "")
    if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/windows/app.rc")
      list(APPEND _PZ_EXTRA_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/windows/app.rc")
    endif()
    add_executable(${target_name} ${PZ_SOURCES} ${_PZ_EXTRA_SRCS})
    if(TARGET pixelzero::desktop_host)
      target_link_libraries(${target_name} PRIVATE pixelzero::desktop_host ${PZ_PACKAGES})
    else()
      target_link_libraries(${target_name} PRIVATE pixelzero::foundation ${PZ_PACKAGES})
    endif()

    # Standardized desktop output layout: builds/<release|debug>/<platform>/<Title>_<plat>_<arch>
    if(CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_BUILD_TYPE STREQUAL "MinSizeRel")
      set(_PZ_MODE "release")
    else()
      set(_PZ_MODE "debug")
    endif()
    if(WIN32)
      set(_PZ_PLAT_DIR "windows")
      set(_PZ_PLAT_TAG "win")
    elseif(APPLE)
      set(_PZ_PLAT_DIR "macos")
      set(_PZ_PLAT_TAG "macos")
    else()
      set(_PZ_PLAT_DIR "linux")
      set(_PZ_PLAT_TAG "linux")
    endif()
    string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" _PZ_ARCH)
    if(_PZ_ARCH MATCHES "amd64|x86_64")
      set(_PZ_ARCH "x86_64")
    elseif(_PZ_ARCH MATCHES "aarch64|arm64")
      set(_PZ_ARCH "arm64")
    endif()

    set(_PZ_OUT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/builds/${_PZ_MODE}/${_PZ_PLAT_DIR}")
    set_target_properties(${target_name} PROPERTIES
      OUTPUT_NAME "${_PZ_SAFE_TITLE}_${_PZ_PLAT_TAG}_${_PZ_ARCH}"
      RUNTIME_OUTPUT_DIRECTORY "${_PZ_OUT_DIR}"
    )

    # Statically link C++ runtime on Windows (MinGW/Clang64) so executables are 100% standalone
    # and launch cleanly from Start Menu / MSIX Share Target without needing libc++.dll in PATH.
    if(WIN32 AND MINGW)
      target_link_options(${target_name} PRIVATE -static-libstdc++ -static-libgcc)
    endif()

    # Hide console terminal window in Windows Release builds (GUI subsystem)
    if(WIN32 AND _PZ_MODE STREQUAL "release")
      target_link_options(${target_name} PRIVATE -mwindows)
    endif()
  endif()

  target_compile_definitions(${target_name} PRIVATE
    PIXELZERO_APP_VERSION="${_PZ_APP_VERSION}"
    PIXELZERO_APP_BUILD=${_PZ_APP_BUILD}
  )
  target_compile_features(${target_name} PRIVATE cxx_std_23)
endfunction()

# ---------------------------------------------------------------------------
# CLI Tool
# ---------------------------------------------------------------------------
if(PIXELZERO_BUILD_CLI AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/cli/CMakeLists.txt")
  add_subdirectory(tools/cli)
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(PIXELZERO_BUILD_TESTS)
  enable_testing()
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    add_subdirectory(tests)
  endif()
endif()
