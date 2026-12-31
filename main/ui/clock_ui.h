#pragma once

#include <stdbool.h>

// The split-flap clock, on a screen of its own: the alternative to turning
// the screen off overnight or at weekends (settings()->sleep_show). Time,
// date, and the weather and runway in use when there is any.

// Show it, or go back to the screen there was before; and while it shows,
// call about once a second for the time. With the display lock held.
void clock_ui_show(bool on);

#if CONFIG_LV_USE_SNAPSHOT
// For development: turn the cards as if the minute had changed.
void clock_ui_debug_flip(void);
#endif
