#pragma once
// PixelZero Vendored stb_image_resize2 compatible header (bilinear 8-bit resizer)

#include <algorithm>
#include <cmath>
#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    STBIR_1CHANNEL = 1,
    STBIR_2CHANNEL = 2,
    STBIR_RGB      = 3,
    STBIR_RGBA     = 4
} stbir_pixel_layout;

inline unsigned char* stbir_resize_uint8_linear(
    const unsigned char* input_pixels, int input_w, int input_h, int input_stride_in_bytes,
    unsigned char* output_pixels, int output_w, int output_h, int output_stride_in_bytes,
    stbir_pixel_layout pixel_layout) {
    if (!input_pixels || !output_pixels || input_w <= 0 || input_h <= 0 || output_w <= 0 || output_h <= 0) {
        return nullptr;
    }
    int channels = static_cast<int>(pixel_layout);
    int in_stride = input_stride_in_bytes > 0 ? input_stride_in_bytes : input_w * channels;
    int out_stride = output_stride_in_bytes > 0 ? output_stride_in_bytes : output_w * channels;

    float sx = static_cast<float>(input_w) / static_cast<float>(output_w);
    float sy = static_cast<float>(input_h) / static_cast<float>(output_h);

    for (int y = 0; y < output_h; ++y) {
        float fy = (static_cast<float>(y) + 0.5f) * sy - 0.5f;
        int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, input_h - 1);
        int y1 = std::clamp(y0 + 1, 0, input_h - 1);
        float wy = std::clamp(fy - static_cast<float>(y0), 0.0f, 1.0f);

        for (int x = 0; x < output_w; ++x) {
            float fx = (static_cast<float>(x) + 0.5f) * sx - 0.5f;
            int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, input_w - 1);
            int x1 = std::clamp(x0 + 1, 0, input_w - 1);
            float wx = std::clamp(fx - static_cast<float>(x0), 0.0f, 1.0f);

            const unsigned char* p00 = input_pixels + y0 * in_stride + x0 * channels;
            const unsigned char* p10 = input_pixels + y0 * in_stride + x1 * channels;
            const unsigned char* p01 = input_pixels + y1 * in_stride + x0 * channels;
            const unsigned char* p11 = input_pixels + y1 * in_stride + x1 * channels;
            unsigned char* dst = output_pixels + y * out_stride + x * channels;

            for (int c = 0; c < channels; ++c) {
                float top = p00[c] * (1.0f - wx) + p10[c] * wx;
                float bot = p01[c] * (1.0f - wx) + p11[c] * wx;
                float val = top * (1.0f - wy) + bot * wy;
                dst[c] = static_cast<unsigned char>(std::clamp(static_cast<int>(val + 0.5f), 0, 255));
            }
        }
    }
    return output_pixels;
}

#ifdef __cplusplus
}
#endif
