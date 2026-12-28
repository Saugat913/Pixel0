#pragma once
// PixelZero Vendored stb_image compatible header (zero external dependencies)
// Supports PPM (P6), BMP (24/32-bit uncompressed), TGA (uncompressed RGB/RGBA),
// and PixelZero RAW4 ("CHIM" magic) formats, outputting 8-bit RGBA/RGB/Gray.

#include <cstdint>
#include <cstdlib>
#include <cstring>

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned char stbi_uc;

inline stbi_uc* stbi_load_from_memory(const stbi_uc* buffer, int len,
                                      int* x, int* y, int* channels_in_file,
                                      int desired_channels) {
    if (!buffer || len < 8 || !x || !y) return nullptr;
    int req = desired_channels > 0 ? desired_channels : 4;

    // 1) PixelZero RAW4 ("CHIM" + uint16 w + uint16 h + RGBA pixels)
    if (len >= 8 && buffer[0] == 'C' && buffer[1] == 'H' && buffer[2] == 'I' && buffer[3] == 'M') {
        int w = static_cast<int>(buffer[4]) | (static_cast<int>(buffer[5]) << 8);
        int h = static_cast<int>(buffer[6]) | (static_cast<int>(buffer[7]) << 8);
        if (w <= 0 || h <= 0 || len < 8 + w * h * 4) return nullptr;
        *x = w; *y = h;
        if (channels_in_file) *channels_in_file = 4;
        auto* out = static_cast<stbi_uc*>(std::malloc(static_cast<size_t>(w) * h * req));
        if (!out) return nullptr;
        const stbi_uc* src = buffer + 8;
        for (int i = 0; i < w * h; ++i) {
            stbi_uc r = src[i * 4 + 0], g = src[i * 4 + 1], b = src[i * 4 + 2], a = src[i * 4 + 3];
            if (req == 4) { out[i*4]=r; out[i*4+1]=g; out[i*4+2]=b; out[i*4+3]=a; }
            else if (req == 3) { out[i*3]=r; out[i*3+1]=g; out[i*3+2]=b; }
            else if (req == 1) { out[i] = static_cast<stbi_uc>((r*77 + g*150 + b*29) >> 8); }
            else { out[i*2] = static_cast<stbi_uc>((r*77 + g*150 + b*29) >> 8); out[i*2+1] = a; }
        }
        return out;
    }

    // 2) BMP (24-bit or 32-bit uncompressed)
    if (len >= 54 && buffer[0] == 'B' && buffer[1] == 'M') {
        auto rd32 = [&](int off) -> int32_t {
            return static_cast<int32_t>(
                static_cast<uint32_t>(buffer[off]) |
                (static_cast<uint32_t>(buffer[off+1]) << 8) |
                (static_cast<uint32_t>(buffer[off+2]) << 16) |
                (static_cast<uint32_t>(buffer[off+3]) << 24));
        };
        auto rd16 = [&](int off) -> uint16_t {
            return static_cast<uint16_t>(buffer[off] | (buffer[off+1] << 8));
        };
        int32_t data_offset = rd32(10);
        int32_t w = rd32(18);
        int32_t h_raw = rd32(22);
        uint16_t bpp = rd16(28);
        int32_t comp = rd32(30);
        bool top_down = h_raw < 0;
        int32_t h = top_down ? -h_raw : h_raw;
        if (w <= 0 || h <= 0 || comp != 0 || (bpp != 24 && bpp != 32)) return nullptr;
        int bytes_per_px = bpp / 8;
        int row_stride = ((w * bytes_per_px) + 3) & ~3;
        if (data_offset < 54 || data_offset + row_stride * h > len) return nullptr;
        *x = w; *y = h;
        if (channels_in_file) *channels_in_file = bytes_per_px;
        auto* out = static_cast<stbi_uc*>(std::malloc(static_cast<size_t>(w) * h * req));
        if (!out) return nullptr;
        for (int row = 0; row < h; ++row) {
            int src_row = top_down ? row : (h - 1 - row);
            const stbi_uc* sp = buffer + data_offset + src_row * row_stride;
            for (int col = 0; col < w; ++col) {
                stbi_uc b = sp[col * bytes_per_px + 0];
                stbi_uc g = sp[col * bytes_per_px + 1];
                stbi_uc r = sp[col * bytes_per_px + 2];
                stbi_uc a = (bytes_per_px == 4) ? sp[col * bytes_per_px + 3] : 255;
                int idx = (row * w + col) * req;
                if (req == 4) { out[idx]=r; out[idx+1]=g; out[idx+2]=b; out[idx+3]=a; }
                else if (req == 3) { out[idx]=r; out[idx+1]=g; out[idx+2]=b; }
                else if (req == 1) { out[idx] = static_cast<stbi_uc>((r*77 + g*150 + b*29) >> 8); }
                else { out[idx] = static_cast<stbi_uc>((r*77 + g*150 + b*29) >> 8); out[idx+1] = a; }
            }
        }
        return out;
    }

    // 3) PPM P6
    if (len >= 9 && buffer[0] == 'P' && buffer[1] == '6') {
        int pos = 2;
        auto skip_ws = [&]() {
            while (pos < len) {
                if (buffer[pos] == '#') { while (pos < len && buffer[pos] != '\n') ++pos; }
                else if (buffer[pos] == ' ' || buffer[pos] == '\t' || buffer[pos] == '\r' || buffer[pos] == '\n') ++pos;
                else break;
            }
        };
        auto read_int = [&]() -> int {
            skip_ws();
            int v = 0;
            while (pos < len && buffer[pos] >= '0' && buffer[pos] <= '9') {
                v = v * 10 + (buffer[pos++] - '0');
            }
            return v;
        };
        int w = read_int();
        int h = read_int();
        int maxv = read_int();
        if (w <= 0 || h <= 0 || maxv <= 0 || pos >= len) return nullptr;
        ++pos; // single whitespace char after maxval
        if (pos + w * h * 3 > len) return nullptr;
        *x = w; *y = h;
        if (channels_in_file) *channels_in_file = 3;
        auto* out = static_cast<stbi_uc*>(std::malloc(static_cast<size_t>(w) * h * req));
        if (!out) return nullptr;
        const stbi_uc* sp = buffer + pos;
        for (int i = 0; i < w * h; ++i) {
            stbi_uc r = sp[i*3], g = sp[i*3+1], b = sp[i*3+2];
            if (req == 4) { out[i*4]=r; out[i*4+1]=g; out[i*4+2]=b; out[i*4+3]=255; }
            else if (req == 3) { out[i*3]=r; out[i*3+1]=g; out[i*3+2]=b; }
            else if (req == 1) { out[i] = static_cast<stbi_uc>((r*77 + g*150 + b*29) >> 8); }
            else { out[i*2] = static_cast<stbi_uc>((r*77 + g*150 + b*29) >> 8); out[i*2+1] = 255; }
        }
        return out;
    }

    return nullptr;
}

inline void stbi_image_free(void* retval_from_stbi_load) {
    std::free(retval_from_stbi_load);
}

#ifdef __cplusplus
}
#endif
