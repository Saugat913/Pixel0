#pragma once
#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t hb_codepoint_t;
typedef int32_t  hb_position_t;

typedef enum {
    HB_DIRECTION_INVALID = 0,
    HB_DIRECTION_LTR = 4,
    HB_DIRECTION_RTL = 5
} hb_direction_t;

struct hb_glyph_info_t {
    hb_codepoint_t codepoint;
    uint32_t cluster;
};

struct hb_glyph_position_t {
    hb_position_t x_advance; // 26.6 fixed point
    hb_position_t y_advance;
    hb_position_t x_offset;
    hb_position_t y_offset;
};

struct hb_buffer_t;
struct hb_font_t;

hb_buffer_t* hb_buffer_create(void);
void hb_buffer_destroy(hb_buffer_t* buffer);
void hb_buffer_set_direction(hb_buffer_t* buffer, hb_direction_t direction);
hb_direction_t hb_buffer_get_direction(hb_buffer_t* buffer);
void hb_buffer_add_utf8(hb_buffer_t* buffer, const char* text, int text_length,
                        unsigned int item_offset, int item_length);
void hb_buffer_guess_segment_properties(hb_buffer_t* buffer);

hb_font_t* hb_font_create_for_size(uint32_t pixel_height);
void hb_font_destroy(hb_font_t* font);

void hb_shape(hb_font_t* font, hb_buffer_t* buffer, const void* features, unsigned int num_features);

hb_glyph_info_t* hb_buffer_get_glyph_infos(hb_buffer_t* buffer, unsigned int* length);
hb_glyph_position_t* hb_buffer_get_glyph_positions(hb_buffer_t* buffer, unsigned int* length);

#ifdef __cplusplus
}
#endif
