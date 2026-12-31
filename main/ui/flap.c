#include "flap.h"

#include <math.h>
#include <string.h>

#include "esp_heap_caps.h"

#define C_BACK 0x030806 // behind the cards, and the cut: the radar's own colours
#define C_TOP 0x0f211a
#define C_BOTTOM 0x0b1913
#define C_INK 0x7cc9a4
#define DIGIT_TENTHS 8  // the digit's height, in tenths of the card's
#define SUB 4           // scan lines a row, for smooth edges
#define CROSSINGS 16    // of one scan line; an 8 has 6
#define FOLDED_SHADE 154 // of 256: how dark a flap is edge on

// Fill digit's outline into m, w x h, centred
static void fill(const digit_t *d, uint8_t *m, int w, int h, float *cover)
{
    const float scale = h * DIGIT_TENTHS / 10.0f / DIGIT_CAP;
    const float x0 = (w - d->advance * scale) / 2, y0 = h / 2.0f + DIGIT_CAP * scale / 2;
    for (int row = 0; row < h; row++) {
        memset(cover, 0, w * sizeof(*cover));
        for (int s = 0; s < SUB; s++) {
            const float y = (y0 - (row + (s + 0.5f) / SUB)) / scale; // in font units
            struct {
                float x;
                int dir;
            } c[CROSSINGS];
            int n = 0;
            for (int k = 0, first = 0; k < d->contours; first = d->ends[k++]) {
                for (int i = first; i < d->ends[k]; i++) {
                    const int16_t *a = d->pts[i], *b = d->pts[i + 1 < d->ends[k] ? i + 1 : first];
                    if ((a[1] <= y) == (b[1] <= y) || n == CROSSINGS) continue;
                    const float x = x0 + (a[0] + (y - a[1]) * (b[0] - a[0]) / (b[1] - a[1])) * scale;
                    int j = n++;
                    for (; j > 0 && c[j - 1].x > x; j--) c[j] = c[j - 1];
                    c[j].x = x;
                    c[j].dir = b[1] > a[1] ? 1 : -1;
                }
            }
            // Inside wherever the outline has wound round
            for (int j = 0, wind = 0; j + 1 < n; j++) {
                wind += c[j].dir;
                if (!wind) continue;
                const float l = fmaxf(c[j].x, 0), r = fminf(c[j + 1].x, w);
                for (int x = (int)l; x < w && x < r; x++) cover[x] += fminf(r, x + 1) - fmaxf(l, x);
            }
        }
        for (int x = 0; x < w; x++) m[row * w + x] = (uint8_t)(fminf(cover[x] / SUB, 1) * 255 + 0.5f);
    }
}

bool flap_init(flap_t *f, int w, int h)
{
    *f = (flap_t){.w = w, .h = h, .radius = w * 7 / 100, .cut = h / 80 < 2 ? 2 : h / 80};
    float *cover = heap_caps_malloc(w * sizeof(*cover), MALLOC_CAP_SPIRAM);
    uint8_t *all = heap_caps_malloc(10 * w * h, MALLOC_CAP_SPIRAM);
    if (!cover || !all) {
        heap_caps_free(cover);
        heap_caps_free(all);
        return false;
    }
    for (int i = 0; i < 10; i++) {
        f->mask[i] = all + i * w * h;
        fill(&DIGITS[i], f->mask[i], w, h, cover);
    }
    heap_caps_free(cover);
    return true;
}

// a of 255 of colour over under, each 8 bits a channel, darkened to shade of 256
static uint16_t mix(uint32_t under, uint32_t over, int a, int shade)
{
    int c[3];
    for (int i = 0; i < 3; i++) {
        const int u = under >> (16 - 8 * i) & 0xff, o = over >> (16 - 8 * i) & 0xff;
        c[i] = (u * (255 - a) + o * a) / 255 * shade >> 8;
    }
    return (uint16_t)((c[0] >> 3) << 11 | (c[1] >> 2) << 5 | c[2] >> 3);
}

static uint32_t rgb888(uint16_t c)
{
    return (uint32_t)(c >> 11) * 255 / 31 << 16 | (uint32_t)(c >> 5 & 63) * 255 / 63 << 8 | (uint32_t)(c & 31) * 255 / 31;
}

// The card's own colour by the digit's coverage
static void shades(uint16_t lut[256], uint32_t card, int shade)
{
    for (int a = 0; a < 256; a++) lut[a] = mix(card, C_INK, a, shade);
}

// Row src of digit's card into px. At a rounded corner, what is there
// already shows round it.
static void put_row(const flap_t *f, uint16_t *px, int digit, int src, const uint16_t lut[256])
{
    const uint8_t *m = f->mask[digit] + src * f->w;
    const int from_edge = src < f->h / 2 ? src : f->h - 1 - src;
    int in = 0;
    if (from_edge < f->radius) {
        const float r = f->radius, dy = r - from_edge - 0.5f, gap = r - sqrtf(r * r - dy * dy);
        in = (int)gap;
        const int part = (int)((1 - (gap - in)) * 255); // of the pixel the edge crosses
        px[in] = mix(rgb888(px[in]), rgb888(lut[m[in]]), part, 256);
        const int right = f->w - 1 - in;
        px[right] = mix(rgb888(px[right]), rgb888(lut[m[right]]), part, 256);
        in++;
    }
    for (int x = in; x < f->w - in; x++) px[x] = lut[m[x]];
}

void flap_draw(const flap_t *f, uint16_t *px, int stride, int from, int to, int phase)
{
    const int half = f->h / 2;
    uint16_t lut[256];
    const uint16_t back = mix(C_BACK, C_BACK, 0, 256);
    for (int y = 0; y < f->h; y++) {
        for (int x = 0; x < f->w; x++) px[y * stride + x] = back;
    }
    // Behind the flap: the new top, and until it lands, the old bottom
    shades(lut, C_TOP, 256);
    for (int y = 0; y < half; y++) put_row(f, px + y * stride, phase > 0 ? to : from, y, lut);
    shades(lut, C_BOTTOM, 256);
    for (int y = half; y < f->h; y++) put_row(f, px + y * stride, phase >= FLAP_DONE ? to : from, y, lut);

    if (phase > 0 && phase < FLAP_DONE) {
        // Falling: slowly at first, fastest through the middle, then settling
        const bool top = phase < FLAP_DONE / 2;
        const float t = top ? phase / (FLAP_DONE / 2.0f) : (FLAP_DONE - phase) / (FLAP_DONE / 2.0f);
        const float open = 1 - t * t; // how much of its height shows
        const int tall = (int)(open * half);
        shades(lut, top ? C_TOP : C_BOTTOM, FOLDED_SHADE + (int)((256 - FOLDED_SHADE) * open));
        for (int i = 0; i < tall; i++) { // out from the middle
            const int out = i * half / tall;
            if (top) put_row(f, px + (half - 1 - i) * stride, from, half - 1 - out, lut);
            else put_row(f, px + (half + i) * stride, to, half + out, lut);
        }
    }
    for (int y = half - f->cut / 2; y < half - f->cut / 2 + f->cut; y++) {
        for (int x = 0; x < f->w; x++) px[y * stride + x] = back;
    }
}
