#pragma once
#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

typedef int32_t FT_Error;
typedef uint32_t FT_UInt;
typedef uint32_t FT_ULong;
typedef int32_t FT_Int;
typedef int32_t FT_Pos;
typedef uint8_t FT_Byte;

struct FT_Vector {
    FT_Pos x;
    FT_Pos y;
};

struct FT_Bitmap {
    unsigned int rows;
    unsigned int width;
    int pitch;
    unsigned char* buffer;
};

struct FT_GlyphSlotRec {
    FT_Bitmap bitmap;
    FT_Int bitmap_left;
    FT_Int bitmap_top;
    FT_Vector advance; // 26.6 fixed point
};
typedef FT_GlyphSlotRec* FT_GlyphSlot;

struct FT_FaceRec {
    FT_GlyphSlot glyph;
    FT_UInt pixel_width;
    FT_UInt pixel_height;
    int ascender;
    int descender;
    int height;
    void* internal_data;
};
typedef FT_FaceRec* FT_Face;

struct FT_LibraryRec;
typedef FT_LibraryRec* FT_Library;

#define FT_LOAD_DEFAULT 0x0
#define FT_LOAD_RENDER  0x4

FT_Error FT_Init_FreeType(FT_Library* alibrary);
FT_Error FT_Done_FreeType(FT_Library library);
FT_Error FT_New_Memory_Face(FT_Library library, const FT_Byte* file_base,
                            long file_size, long face_index, FT_Face* aface);
FT_Error FT_Done_Face(FT_Face face);
FT_Error FT_Set_Pixel_Sizes(FT_Face face, FT_UInt pixel_width, FT_UInt pixel_height);
FT_Error FT_Load_Char(FT_Face face, FT_ULong char_code, int32_t load_flags);

#ifdef __cplusplus
}
#endif
