#pragma once

#include <stdbool.h>
#include <stdint.h>

// A split-flap digit card, drawn straight into RGB565 pixels: no LVGL, so
// the host tests can draw one too. clock_ui.c puts four on the screen.

// A digit's outline in font units, y up from the baseline (digits.c, made
// by tools/make_digits.py)
typedef struct {
    const int16_t (*pts)[2];
    const uint16_t *ends; // of each contour, in pts
    int contours;
    int advance;
} digit_t;
extern const digit_t DIGITS[10];
extern const int DIGIT_CAP; // height of a flat-topped digit

typedef struct {
    int w, h;          // of a card
    int radius;        // of its corners
    int cut;           // height of the line across its middle
    uint8_t *mask[10]; // each digit filled, w * h of coverage; in PSRAM
} flap_t;

// Fill the digits for cards w x h (h even). False without the memory.
bool flap_init(flap_t *f, int w, int h);

#define FLAP_DONE 1000

// Draw a card, stride pixels to a row, turning from one digit to another: at
// 0 all from, at FLAP_DONE all to. The top half of from folds down to the
// middle, then the bottom half of to falls into place.
void flap_draw(const flap_t *f, uint16_t *px, int stride, int from, int to, int phase);
