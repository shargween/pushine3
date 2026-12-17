/* Drawing into XRGB pixel buffers: text in the fonts of font.h, antialiased shapes */
#pragma once
#include <stdint.h>

struct canvas {
    uint32_t *px;
    int w, h;
};

enum font_id { FONT_LABEL, FONT_BOLD, FONT_BIG };     /* 15 px, 17 px bold, 33 px */

void canvas_clear(struct canvas *c, uint32_t color);
int text_width(enum font_id font, const char *s);
/* y is the top of the line. Returns the x after the text. */
int draw_text(struct canvas *c, enum font_id font, int x, int y, const char *s, uint32_t color);
void draw_text_centered(struct canvas *c, enum font_id font, int x0, int x1, int y, const char *s, uint32_t color);
/* Filled when stroke is 0, else outlined with that width */
void draw_round_rect(struct canvas *c, int x0, int y0, int x1, int y1, float radius, float stroke, uint32_t color);
void draw_power_icon(struct canvas *c, float cx, float cy, float radius, float stroke, uint32_t color);
/* Copies the canvas to the framebuffer rows from y0 on, and writes only the rows that differ */
void canvas_show(const struct canvas *c, int y0);
