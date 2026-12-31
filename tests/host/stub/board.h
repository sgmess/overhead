#pragma once
// The one board call the host tests reach (backlight.c); test_backlight.c defines it
void board_set_brightness(int percent);
// And the display lock (rain.c)
static inline void board_lock(void) {}
static inline void board_unlock(void) {}
