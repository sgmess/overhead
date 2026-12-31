// main/ui/flap.c on the PC: the split-flap clock's digits and their turning.
// FLAP_PPM=file writes a picture of them.

#include "fake.h"

#include <stdlib.h>
#include <string.h>

#include "../../main/ui/digits.c"
#include "../../main/ui/flap.c"

#define W 262
#define H 410
#define EDGE 8 // pixels past each side, which must stay as they were
#define STRIDE (W + 2 * EDGE)
static uint16_t s_px[STRIDE * (H + 2 * EDGE)];

static uint16_t *draw(const flap_t *f, int from, int to, int phase)
{
    for (int i = 0; i < STRIDE * (H + 2 * EDGE); i++) s_px[i] = 0xdead;
    uint16_t *px = s_px + EDGE * STRIDE + EDGE;
    flap_draw(f, px, STRIDE, from, to, phase);
    return px;
}

static bool edges_kept(void)
{
    for (int y = 0; y < H + 2 * EDGE; y++) {
        for (int x = 0; x < STRIDE; x++) {
            const bool in = x >= EDGE && x < EDGE + W && y >= EDGE && y < EDGE + H;
            if (!in && s_px[y * STRIDE + x] != 0xdead) return false;
        }
    }
    return true;
}

// Rows top to bottom - 1 the same in two drawings
static bool same(const uint16_t *a, const uint16_t *b, int top, int bottom)
{
    for (int y = top; y < bottom; y++) {
        if (memcmp(a + y * STRIDE, b + y * STRIDE, W * sizeof(*a)) != 0) return false;
    }
    return true;
}

static uint16_t *keep(const uint16_t *px)
{
    uint16_t *c = calloc(STRIDE * H, sizeof(*c));
    for (int y = 0; y < H; y++) memcpy(c + y * STRIDE, px + y * STRIDE, W * sizeof(*c));
    return c;
}

int main(void)
{
    flap_t f;
    CHECK(flap_init(&f, W, H) && f.radius == 18 && f.cut == 5, "cards %d x %d", W, H);

    printf("The digits\n");
    bool centred = true, solid = true;
    for (int d = 0; d < 10; d++) {
        int top = H, bottom = 0, full = 0;
        for (int y = 0; y < H; y++) {
            for (int x = 0; x < W; x++) {
                if (f.mask[d][y * W + x] < 128) continue;
                if (y < top) top = y;
                if (y > bottom) bottom = y;
                full++;
            }
        }
        if (abs(top + bottom - H) > 6 || bottom - top < H * 78 / 100 || bottom - top > H * 83 / 100) centred = false;
        if (full < W * H / 7 || full > W * H / 2) solid = false;
    }
    CHECK(centred, "each centred on the hinge, 80%% of the card high");
    CHECK(solid, "each filled");
    CHECK(f.mask[0][H / 2 * W + W / 2] == 0, "a hole in the 0");
    CHECK(f.mask[8][H * 30 / 100 * W + W / 2] == 0 && f.mask[8][H * 70 / 100 * W + W / 2] == 0 &&
              f.mask[8][H * 48 / 100 * W + W / 2] == 255, "two in the 8");

    printf("Turning\n");
    const int cut0 = H / 2 - f.cut, cut1 = H / 2 + f.cut;
    uint16_t *three = keep(draw(&f, 3, 3, FLAP_DONE)), *four = keep(draw(&f, 4, 4, FLAP_DONE));
    CHECK(same(draw(&f, 3, 4, 0), three, 0, H), "not begun: the old digit");
    CHECK(same(draw(&f, 3, 4, FLAP_DONE), four, 0, H), "done: the new one");
    uint16_t *px = draw(&f, 3, 4, FLAP_DONE / 2);
    CHECK(same(px, four, 0, cut0) && same(px, three, cut1, H), "half way: the new top over the old bottom");
    px = draw(&f, 3, 4, 300);
    CHECK(same(px, four, 0, H / 10) && !same(px, four, H / 4, cut0) && same(px, three, cut1, H),
          "before that: the old top folding down over the new");
    px = draw(&f, 3, 4, 700);
    CHECK(same(px, four, 0, cut0) && same(px, three, H * 9 / 10, H) && !same(px, three, cut1, H * 3 / 4),
          "after: the new bottom falling over the old");
    bool kept = true;
    for (int p = 0; p <= FLAP_DONE; p += 7) {
        draw(&f, p % 10, (p + 1) % 10, p);
        kept = kept && edges_kept();
    }
    CHECK(kept, "nothing drawn outside the card");

    flap_t s;
    CHECK(flap_init(&s, 148, 236), "a smaller one, for portrait");

    const char *path = getenv("FLAP_PPM");
    FILE *out = path ? fopen(path, "wb") : NULL;
    if (out) {
        static const int PHASE[] = {FLAP_DONE, 150, 300, 420, 600, 750};
        enum { N = 6 };
        fprintf(out, "P6 %d %d 255\n", N * STRIDE, 2 * H + 2 * EDGE);
        uint16_t *all = calloc(N * STRIDE * (2 * H + 2 * EDGE), sizeof(*all));
        for (int i = 0; i < N; i++) {
            flap_draw(&f, all + i * STRIDE, N * STRIDE, 3, i ? 4 : 3, PHASE[i]);
            flap_draw(&f, all + (H + 2 * EDGE) * N * STRIDE + i * STRIDE, N * STRIDE, i ? i + 4 : 0, 0, i ? 0 : 1000);
        }
        for (int i = 0; i < N * STRIDE * (2 * H + 2 * EDGE); i++) {
            const uint32_t c = rgb888(all[i]);
            fputc(c >> 16, out);
            fputc(c >> 8 & 255, out);
            fputc(c & 255, out);
        }
        fclose(out);
    }
    return fake_done();
}
