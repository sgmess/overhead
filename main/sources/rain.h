#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

// Rain radar around the centre from LibreWXR (https://librewxr.net, free, no
// key; its data is CC-BY 4.0 and wants the credit "Weather data via
// LibreWXR"), handed to the radar to draw under the traffic. A new picture
// comes every ten minutes.

#define RAIN_N 512          // cells each way
#define RAIN_CELL_NM 0.4f   // so 102 NM each way from the centre: the largest range
#define RAIN_OLD_S (45 * 60) // a picture older than this isn't shown

typedef struct {
    double lat, lon; // the centre it is for
    time_t frame;    // when the radars saw it
    // Twice the dBZ, 0 for none; north first, west first. The centre is
    // between the middle four cells.
    uint8_t v[RAIN_N][RAIN_N];
} rain_map_t;

// Start the task that fetches while settings()->show_rain
void rain_start(void);

// The setting or the centre changed: fetch, or drop the picture, now. Safe
// from any task.
void rain_refresh(void);

typedef struct {
    const char *state; // "off", "loading", "ok" or "error"
    time_t frame;      // the picture shown; 0 for none
} rain_status_t;

void rain_get_status(rain_status_t *out);
