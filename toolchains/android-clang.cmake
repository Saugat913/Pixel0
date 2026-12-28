# PixelZero Android Clang Toolchain (In-Folder NDK Hook)
# Resolves NDK from vendor/ndk, .resources/android-ndk, ANDROID_NDK_HOME, ANDROID_NDK_ROOT, or local SDK.

if(NOT DEFINED PIXELZERO_ANDROID_ABI)
  if(DEFINED ANDROID_ABI AND NOT ANDROID_ABI STREQUAL "")
    set(PIXELZERO_ANDROID_ABI "${ANDROID_ABI}" CACHE STRING "Target Android ABI")
  else()
    set(PIXELZERO_ANDROID_ABI "arm64-v8a" CACHE STRING "Target Android ABI")
  endif()
endif()

if(NOT DEFINED PIXELZERO_ANDROID_API)
  set(PIXELZERO_ANDROID_API 28 CACHE STRING "Android API Level (28+ for Vulkan 1.1)")
endif()

get_filename_component(_PIXELZERO_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

set(_NDK_CANDIDATES
  "${_PIXELZERO_ROOT}/vendor/ndk"
  "${_PIXELZERO_ROOT}/.resources/android-ndk"
  "$ENV{ANDROID_NDK_HOME}"
  "$ENV{ANDROID_NDK_ROOT}"
  "$ENV{LOCALAPPDATA}/Android/Sdk/ndk/28.2.13676358"
  "$ENV{LOCALAPPDATA}/Android/Sdk/ndk/26.1.10909125"
)

set(PIXELZERO_ANDROID_NDK "")
foreach(_cand IN LISTS _NDK_CANDIDATES)
  if(_cand)
    file(TO_CMAKE_PATH "${_cand}" _cand_norm)
    if(EXISTS "${_cand_norm}/toolchains/llvm/prebuilt")
      set(PIXELZERO_ANDROID_NDK "${_cand_norm}")
      break()
    endif()
  endif()
endforeach()

if(NOT PIXELZERO_ANDROID_NDK)
  message(FATAL_ERROR
    "PixelZero Android NDK not found. Place NDK in vendor/ndk/, run `pixelzero doctor --fix`, "
    "or set ANDROID_NDK_HOME."
  )
endif()

set(ANDROID_ABI "${PIXELZERO_ANDROID_ABI}" CACHE STRING "" FORCE)
set(ANDROID_PLATFORM "android-${PIXELZERO_ANDROID_API}" CACHE STRING "" FORCE)
set(ANDROID_STL "c++_static" CACHE STRING "" FORCE)
set(ANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES ON CACHE BOOL "" FORCE)

include("${PIXELZERO_ANDROID_NDK}/build/cmake/android.toolchain.cmake")

add_compile_definitions(PIXELZERO_PLATFORM_ANDROID=1 PIXELZERO_BACKEND_VULKAN=1)
add_link_options(-Wl,-z,max-page-size=16384)
