// main/ui/backlight.c on the PC: when the screen goes off, overnight and
// at weekends.

#include "fake.h"

#include <stdlib.h>

#define time(x) fake_time(x)
#include "../../main/ui/backlight.c"
#undef time

static int g_level = -1;
void board_set_brightness(int percent)
{
    g_level = percent;
}

// Local time on day (of December 2026; the 11th is a Friday) at hh:mm
static void at(int day, int hh, int mm)
{
    struct tm tm = {.tm_year = 126, .tm_mon = 11, .tm_mday = day, .tm_hour = hh, .tm_min = mm, .tm_isdst = -1};
    g_now = mktime(&tm);
}

// Whether the screen is off at that time, untouched for long enough
static bool off_at(int day, int hh, int mm)
{
    at(day, hh, mm);
    return backlight_update(false, WAKE_MS);
}

int main(void)
{
    setenv("TZ", "GMT0BST,M3.5.0/1,M10.5.0", 1);
    tzset();
    g_set = (settings_t){.brightness = 80, .sleep = true, .sleep_from = 23 * 60, .sleep_to = 7 * 60};

    printf("Overnight\n");
    CHECK(!off_at(9, 22, 59) && g_level == 80, "Wednesday 22:59: on, at %d", g_level);
    CHECK(off_at(9, 23, 0) && g_level == 0, "Wednesday 23:00: off");
    CHECK(off_at(10, 6, 59), "Thursday 06:59: off");
    CHECK(!off_at(10, 7, 0), "Thursday 07:00: on");
    CHECK(!off_at(12, 12, 0), "Saturday noon: on, without the weekend");
    at(9, 23, 30);
    CHECK(!backlight_update(false, WAKE_MS - 1) && g_level == 80, "touched a moment ago: on");

    printf("All weekend, with the nights\n");
    g_set.sleep_weekend = true;
    CHECK(!off_at(11, 22, 59), "Friday 22:59: on");
    CHECK(off_at(11, 23, 0), "Friday 23:00: off");
    CHECK(off_at(12, 7, 0) && off_at(12, 12, 0) && off_at(12, 23, 59), "all Saturday: off");
    CHECK(off_at(13, 7, 0) && off_at(13, 18, 0), "all Sunday: off");
    CHECK(off_at(14, 0, 0) && off_at(14, 6, 59), "Monday until 07:00: off");
    CHECK(!off_at(14, 7, 0), "Monday 07:00: on");
    at(12, 12, 0);
    CHECK(!backlight_update(false, 1000), "a touch wakes it at the weekend too");

    printf("The clock instead\n");
    g_set.sleep_show = SLEEP_CLOCK;
    CHECK(off_at(12, 12, 0) && g_level == 80, "asleep, but lit at %d", g_level);
    g_set.dim_mode = 2;
    g_set.dim_from = 22 * 60;
    g_set.dim_to = 6 * 60;
    g_set.dim_brightness = 5;
    CHECK(off_at(12, 23, 0) && g_level == 5, "at the night level when it is night: %d", g_level);
    g_set.sleep_show = SLEEP_OFF;
    g_set.dim_mode = 0;
    CHECK(off_at(12, 23, 0) && g_level == 0, "off again without it");

    printf("All weekend alone\n");
    g_set.sleep = false;
    CHECK(!off_at(11, 23, 30), "Friday 23:30: on");
    CHECK(off_at(12, 0, 0) && off_at(13, 23, 59), "Saturday 00:00 to Sunday 23:59: off");
    CHECK(!off_at(14, 0, 0) && !off_at(15, 2, 0), "Monday 00:00 and Tuesday night: on");

    printf("Neither, and no clock\n");
    g_set.sleep_weekend = false;
    CHECK(!off_at(12, 12, 0), "Saturday noon with neither: on");
    g_set.sleep = g_set.sleep_weekend = true;
    g_now = 1000; // 1970: not set yet
    CHECK(!backlight_update(false, WAKE_MS), "before the clock is set: on");
    return fake_done();
}
