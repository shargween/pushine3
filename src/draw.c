#include "draw.h"
#include <math.h>
#include <string.h>

#include "font.h"
#include "pushine3.h"

static const struct font *const fonts[] = { [FONT_LABEL] = &font_label, [FONT_BOLD] = &font_wordmark,
                                            [FONT_BIG] = &font_big };

static const struct glyph *glyph_of(const struct font *f, int c)
{
    return &f->glyphs[c >= 32 && c < 127 ? c - 32 : '?' - 32];
}

static uint32_t blend(uint32_t bg, uint32_t fg, float a)       /* a: 0..1 */
{
    uint32_t out = 0;
    for (int sh = 0; sh <= 16; sh += 8)
        out |= (uint32_t)(((bg >> sh) & 0xff) * (1 - a) + ((fg >> sh) & 0xff) * a + 0.5f) << sh;
    return out;
}

static void plot(struct canvas *c, int x, int y, uint32_t color, float a)
{
    if (a > 0 && x >= 0 && x < c->w && y >= 0 && y < c->h)
        c->px[y * c->w + x] = blend(c->px[y * c->w + x], color, a);
}

void canvas_clear(struct canvas *c, uint32_t color)
{
    for (int i = 0; i < c->w * c->h; i++)
        c->px[i] = color;
}

int text_width(enum font_id font, const char *s)
{
    int w = 0;
    for (; *s; s++)
        w += glyph_of(fonts[font], (unsigned char)*s)->advance;
    return w / 64;
}

int draw_text(struct canvas *c, enum font_id font, int x, int y, const char *s, uint32_t color)
{
    const struct font *f = fonts[font];
    int pen = x * 64;
    for (; *s; s++) {
        const struct glyph *g = glyph_of(f, (unsigned char)*s);
        int gx = pen / 64 + g->x, gy = y + g->y;
        for (int j = 0; j < g->h; j++)
            for (int i = 0; i < g->w; i++)
                plot(c, gx + i, gy + j, color, f->alpha[g->offset + j * g->w + i] / 15.0f);
        pen += g->advance;
    }
    return pen / 64;
}

void draw_text_centered(struct canvas *c, enum font_id font, int x0, int x1, int y, const char *s, uint32_t color)
{
    draw_text(c, font, x0 + (x1 - x0 - text_width(font, s)) / 2, y, s, color);
}

/* Coverage of a pixel whose center is d px inside the edge of a shape (outside: d < 0) */
static float coverage(float d)
{
    return d >= 0.5f ? 1 : d <= -0.5f ? 0 : d + 0.5f;
}

static float max2(float a, float b)
{
    return a > b ? a : b;
}

/* Distance of x, y inside a rounded rectangle (outside: negative) */
static float in_round_rect(float x, float y, float x0, float y0, float x1, float y1, float r)
{
    float dx = fabsf(x - (x0 + x1) / 2) - ((x1 - x0) / 2 - r), dy = fabsf(y - (y0 + y1) / 2) - ((y1 - y0) / 2 - r);
    float ox = max2(dx, 0), oy = max2(dy, 0);
    return r - sqrtf(ox * ox + oy * oy) - (dx < 0 && dy < 0 ? max2(dx, dy) : 0);
}

void draw_round_rect(struct canvas *c, int x0, int y0, int x1, int y1, float radius, float stroke, uint32_t color)
{
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            float d = in_round_rect(x + 0.5f, y + 0.5f, x0, y0, x1, y1, radius);
            plot(c, x, y, color, stroke > 0 ? coverage(d) - coverage(d - stroke) : coverage(d));
        }
}

/* A ring open at the top, with round ends, and a bar through the opening */
void draw_power_icon(struct canvas *c, float cx, float cy, float radius, float stroke, uint32_t color)
{
    const float gap = 0.70f;                  /* half the opening, in radians from the top */
    float ex = radius * sinf(gap), ey = -radius * cosf(gap), half = stroke / 2;
    int r = (int)(radius + stroke) + 1;
    for (int y = (int)cy - r; y <= (int)cy + r; y++)
        for (int x = (int)cx - r; x <= (int)cx + r; x++) {
            float px = x + 0.5f - cx, py = y + 0.5f - cy, d = -1e9f;
            if (fabsf(atan2f(px, -py)) > gap)
                d = half - fabsf(sqrtf(px * px + py * py) - radius);
            for (int k = -1; k <= 1; k += 2)
                d = max2(d, half - hypotf(px - k * ex, py - ey));
            float by = py < -radius - 1 ? py + radius + 1 : py > -radius / 4 ? py + radius / 4 : 0;
            d = max2(d, half - hypotf(px, by));
            plot(c, x, y, color, coverage(d));
        }
}

void canvas_show(const struct canvas *c, int y0)
{
    if (!fb || c->w != fb_w)
        return;
    for (int y = 0; y < c->h; y++) {
        if (y0 + y < 0 || y0 + y >= fb_h)
            continue;
        uint32_t *row = fb + (size_t)(y0 + y) * fb_stride;
        const uint32_t *src = c->px + (size_t)y * c->w;
        if (memcmp(row, src, (size_t)c->w * 4))
            memcpy(row, src, (size_t)c->w * 4);
    }
}
