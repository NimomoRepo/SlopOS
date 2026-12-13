#pragma once
#include <stdint.h>

extern const uint8_t font_mono_8x16[256][16];

typedef struct { int16_t adv16; int8_t xoff, yoff; uint8_t w, h; uint32_t off; } ui_glyph;
typedef struct { int ascent, descent, line; ui_glyph g[95]; const uint8_t *data; } ui_font;

extern const ui_font font_ui, font_ui_bold, font_ui_big, font_ui_huge;
