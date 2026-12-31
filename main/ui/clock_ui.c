#include "clock_ui.h"

#include "flap.h"
#include "radar_priv.h"

#define FLIP_MS 520
#define FRAME_MS 20 // at most; drawing takes longer
#define CARDS 4

// By the display's width, in thousandths, and fonts by the pixel sizes
// there are. The Tab5 has the first two, the round boards the last.
typedef struct {
    int card_w, card_h, gap, dot, dot_pad;
    int date_gap, wx_gap, line_gap;
    const lv_font_t *date, *wx;
} look_t;
#ifdef HAS_LIST
static const look_t LANDSCAPE = {205, 320, 12, 20, 7, 26, 9, 4, &lv_font_montserrat_48, &lv_font_montserrat_32};
static const look_t PORTRAIT = {205, 330, 12, 20, 7, 60, 24, 10, &lv_font_montserrat_32, &lv_font_montserrat_24};
#else
static const look_t ROUND = {190, 310, 12, 20, 7, 36, 14, 7, &lv_font_montserrat_32, &lv_font_montserrat_24};
#endif

// Its own screen, not a cover over the radar: LVGL would draw the radar
// under a cover for every frame of a flip
static lv_obj_t *s_screen, *s_before;
static lv_obj_t *s_card_obj[CARDS], *s_date, *s_wx1_lbl, *s_wx2_lbl;
static lv_draw_buf_t *s_buf[CARDS];
static flap_t s_flap;
static int8_t s_from[CARDS], s_to[CARDS]; // the digits, turning from one to the other
static int64_t s_flip_us;
static lv_timer_t *s_flip_timer;
static bool s_failed;

static void draw_card(int i, int phase)
{
    flap_draw(&s_flap, (uint16_t *)s_buf[i]->data, s_buf[i]->header.stride / 2, s_from[i], s_to[i], phase);
    lv_obj_invalidate(s_card_obj[i]);
}

static void on_flip(lv_timer_t *t)
{
    const int64_t ms = (esp_timer_get_time() - s_flip_us) / 1000;
    const int phase = ms >= FLIP_MS ? FLAP_DONE : (int)(ms * FLAP_DONE / FLIP_MS);
    for (int i = 0; i < CARDS; i++) {
        if (s_from[i] == s_to[i]) continue;
        draw_card(i, phase);
        if (phase == FLAP_DONE) s_from[i] = s_to[i];
    }
    if (phase == FLAP_DONE) lv_timer_pause(t);
}

static lv_obj_t *line(const lv_font_t *font, uint32_t color, int y)
{
    lv_obj_t *l = make_label(s_screen, font, color);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, y);
    return l;
}

static bool create(void)
{
    const int w = lv_display_get_horizontal_resolution(NULL), h = lv_display_get_vertical_resolution(NULL);
#ifdef HAS_LIST
    const look_t *k = w > h ? &LANDSCAPE : &PORTRAIT;
#else
    const look_t *k = &ROUND;
#endif
    const int cw = w * k->card_w / 1000, ch = w * k->card_h / 1000 & ~1;
    if (!flap_init(&s_flap, cw, ch)) return false;
    for (int i = 0; i < CARDS; i++) {
        s_buf[i] = lv_draw_buf_create(cw, ch, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO);
        if (!s_buf[i]) return false;
    }

    s_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_screen, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_screen, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_screen, false);

    const int gap = w * k->gap / 1000, dot = w * k->dot / 1000, dot_pad = w * k->dot_pad / 1000;
    const int date_h = lv_font_get_line_height(k->date), wx_h = lv_font_get_line_height(k->wx);
    const int date_y = ch + w * k->date_gap / 1000, wx1_y = date_y + date_h + w * k->wx_gap / 1000;
    const int wx2_y = wx1_y + wx_h + w * k->line_gap / 1000;
    const int top = (h - (wx2_y + wx_h)) / 2;
    const int colon = dot + 2 * dot_pad;
    int x = (w - (CARDS * cw + CARDS * gap + colon)) / 2;
    for (int i = 0; i < CARDS; i++) {
        if (i == CARDS / 2) {
            for (int j = -1; j <= 1; j += 2) {
                lv_obj_t *d = lv_obj_create(s_screen);
                lv_obj_remove_style_all(d);
                lv_obj_set_size(d, dot, dot);
                lv_obj_set_pos(d, x + dot_pad, top + ch / 2 - dot / 2 + j * (ch * 11 / 100 + dot / 2));
                lv_obj_set_style_bg_color(d, lv_color_hex(C_TEXT), 0);
                lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
                lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
            }
            x += colon + gap;
        }
        s_card_obj[i] = lv_canvas_create(s_screen);
        lv_canvas_set_draw_buf(s_card_obj[i], s_buf[i]);
        lv_obj_set_pos(s_card_obj[i], x, top);
        x += cw + gap;
    }
    s_date = line(k->date, C_TEXT, top + date_y);
    lv_obj_set_style_text_letter_space(s_date, 2, 0);
    s_wx1_lbl = line(k->wx, C_DIM, top + wx1_y);
    lv_label_set_recolor(s_wx1_lbl, true); // an old report's time
    s_wx2_lbl = line(k->wx, C_DIM, top + wx2_y);
    s_flip_timer = lv_timer_create(on_flip, FRAME_MS, NULL);
    lv_timer_pause(s_flip_timer);
    return true;
}

// The time into the cards: at once, or turning those that changed
static void set_digits(const int8_t d[CARDS], bool turn)
{
    bool turning = false;
    for (int i = 0; i < CARDS; i++) {
        if (turn && d[i] == s_to[i]) continue;
        s_from[i] = turn ? s_to[i] : d[i];
        s_to[i] = d[i];
        if (turn) turning = true;
        else draw_card(i, FLAP_DONE);
    }
    if (!turning) return;
    s_flip_us = esp_timer_get_time();
    lv_timer_resume(s_flip_timer);
}

static void update(bool turn)
{
    static const char *const DAY[] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
    static const char *const MONTH[] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                        "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
    const time_t now = time(NULL);
    struct tm tm;
    if (settings()->clock == 0) gmtime_r(&now, &tm); // as the radar's clock
    else localtime_r(&now, &tm);
    set_digits((const int8_t[CARDS]){tm.tm_hour / 10, tm.tm_hour % 10, tm.tm_min / 10, tm.tm_min % 10}, turn);
    char buf[80], l2[80];
    snprintf(buf, sizeof(buf), "%s %d %s", DAY[tm.tm_wday], tm.tm_mday, MONTH[tm.tm_mon]);
    set_text_if_changed(s_date, buf);
    fmt_clock_weather(buf, sizeof(buf), l2, sizeof(l2));
    set_text_if_changed(s_wx1_lbl, buf);
    set_text_if_changed(s_wx2_lbl, l2);
}

void clock_ui_show(bool on)
{
    if (!on) {
        if (!s_before) return;
        lv_timer_pause(s_flip_timer);
        lv_screen_load(s_before);
        s_before = NULL;
        return;
    }
    if (s_before) {
        update(true);
        return;
    }
    if (s_failed) return;
    if (!s_screen && !create()) {
        s_failed = true; // the radar stays, as it was
        return;
    }
    s_before = lv_screen_active();
    update(false);
    lv_screen_load(s_screen);
}

#if CONFIG_LV_USE_SNAPSHOT
void clock_ui_debug_flip(void)
{
    if (!s_before) return;
    for (int i = 0; i < CARDS; i++) s_from[i] = (s_to[i] + 9) % 10;
    s_flip_us = esp_timer_get_time();
    lv_timer_resume(s_flip_timer);
}
#endif
