// Default PixelZero Android JNI `extern "C"` Bridge Template
// Automatically compiled and linked when building with toolchains/android-clang.cmake.

#include <cstdint>
#include <cstring>

#if defined(__ANDROID__)
#include <jni.h>
#endif

extern "C" {

// Example direct C-ABI connector symbol callable from C++ via pixelzero::connector::call_raw(...)
int32_t pixelzero_android_connector_ping(const char* input, char* out_buf, int32_t out_cap) {
    if (!out_buf || out_cap <= 0) return -1;
    const char* prefix = "android-jni:";
    const char* body = input ? input : "";
    int32_t plen = static_cast<int32_t>(std::strlen(prefix));
    int32_t blen = static_cast<int32_t>(std::strlen(body));
    int32_t total = plen + blen;
    if (total + 1 > out_cap) return -2;
    std::memcpy(out_buf, prefix, static_cast<size_t>(plen));
    std::memcpy(out_buf + plen, body, static_cast<size_t>(blen) + 1);
    return total;
}

} // extern "C"
