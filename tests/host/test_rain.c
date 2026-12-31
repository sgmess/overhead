// main/sources/rain.c on the PC: the index, which tiles a centre needs, and
// that rain lands where the scope would draw an aircraft over it.

#include "fake.h"
#include <time.h>
#define time fake_time
#include "rain.c"
#undef time

#include <stdlib.h>

// A tile is made for the URL asked for: dry, but for a storm of 50 dBZ
// within STORM_PX of g_lat, g_lon
#define STORM_PX 2
static double g_lat, g_lon;
static int g_tiles, g_tile_px = TILE_PX;

int stbi_info_from_memory(stbi_uc const *b, int len, int *x, int *y, int *comp)
{
    *x = *y = g_tile_px;
    return 1;
}

stbi_uc *stbi_load_from_memory(stbi_uc const *b, int len, int *x, int *y, int *comp, int req)
{
    int size, z, tx, ty;
    const char *p = strstr(g_http.last_url, "/512/");
    if (!p || sscanf(p, "/%d/%d/%d/%d/255/0_0.png", &size, &z, &tx, &ty) != 4) return NULL;
    g_tiles++;
    const double world = size * pow(2, z), phi = g_lat * M_PI / 180;
    const double sx = (g_lon + 180) / 360 * world - tx * size;
    const double sy = (1 - log(tan(phi) + 1 / cos(phi)) / M_PI) / 2 * world - ty * size;
    stbi_uc *px = calloc(size, size);
    for (int r = 0; r < size; r++) {
        for (int c = 0; c < size; c++) {
            if (hypot(c + 0.5 - sx, r + 0.5 - sy) <= STORM_PX) px[r * size + c] = (50 + 32) * 2;
        }
    }
    return px;
}
void stbi_image_free(void *p) { free(p); }
const char *stbi_failure_reason(void) { return "fake"; }

static rain_map_t *g_map; // the radar's
void radar_ui_set_rain(rain_map_t *map)
{
    free(g_map);
    g_map = map;
}

static const char INDEX[] =
    "{\"version\":\"2.0\",\"radar\":{\"past\":[{\"time\":1798713600,\"path\":\"/v2/radar/1798713600\"},"
    "{\"time\":1798714200,\"path\":\"/v2/radar/1798714200\"},{\"time\":1798714900,\"path\":\"/../x?y\"},"
    "{\"time\":\"9\",\"path\":\"/a\"},{\"time\":1798714900}],"
    "\"nowcast\":[{\"time\":1798714800,\"path\":\"/v2/radar/1798714800\"}]}}";

// The storm put (east, north) NM of a centre: how far off, in cells, the
// middle of what came is; and its level
static double miss(double lat, double lon, double east, double north, int *level)
{
    g_set.lat = lat;
    g_set.lon = lon;
    g_lat = lat + north / 60;
    g_lon = lon + east / (60 * cos(lat * M_PI / 180));
    if (g_lon > 180) g_lon -= 360;
    g_tiles = 0;
    rain_refresh();
    step();
    *level = 0;
    if (!g_map) return INFINITY;
    double sr = 0, sc = 0;
    int n = 0;
    for (int r = 0; r < RAIN_N; r++) {
        for (int c = 0; c < RAIN_N; c++) {
            if (!g_map->v[r][c]) continue;
            *level = g_map->v[r][c];
            sr += r;
            sc += c;
            n++;
        }
    }
    if (!n) return INFINITY;
    return hypot(sc / n - (east / RAIN_CELL_NM + (RAIN_N - 1) / 2.0),
                 sr / n - ((RAIN_N - 1) / 2.0 - north / RAIN_CELL_NM));
}

int main(void)
{
    g_now = 1798714500;
    g_http = (struct fake_http){.body = INDEX, .status = 200};
    int level;

    printf("Off\n");
    CHECK(step() == 0 && g_http.requests == 0 && strcmp(s_state, "off") == 0, "nothing asked for");

    printf("Where rain lands\n");
    g_set.show_rain = true;
    static const struct {
        const char *name;
        double lat, lon, east, north;
    } AT[] = {
        {"London, 40 NE", 51.5, -0.1, 28, 28},      {"London, 95 W", 51.5, -0.1, -95, 0},
        {"London, 95 S", 51.5, -0.1, 0, -95},       {"overhead", 51.5, -0.1, 0, 0},
        {"Sydney, 60 SE", -33.9, 151.2, 42, -42},   {"Fiji, across 180", -17.8, 179.5, 60, 10},
        {"Quito, on the equator", 0, -78.5, 20, 5}, {"Tromso, 80 N", 69.7, 18.9, 0, 80},
        {"Svalbard, 90 E", 78.2, 15.5, 90, 0},
    };
    for (size_t i = 0; i < sizeof(AT) / sizeof(AT[0]); i++) {
        const double off = miss(AT[i].lat, AT[i].lon, AT[i].east, AT[i].north, &level);
        CHECK(off < 1.5 && level == 100 && g_tiles <= 9, "%s: %.2f cells out, %d dBZ, %d tiles", AT[i].name, off,
              level / 2, g_tiles);
    }
    CHECK(miss(90, 0, 10, -10, &level) >= 0 && miss(-90, 180, 0, 0, &level) >= 0, "at the poles, no crash");

    printf("Which picture\n");
    miss(51.5, -0.1, 0, 0, &level);
    CHECK(g_map && g_map->frame == 1798714200 && strstr(g_http.last_url, "/v2/radar/1798714200/512/6/"),
          "the newest observed, not the forecast nor a bad path");
    int asked = g_http.requests;
    CHECK(step() == CHECK_S && g_http.requests == asked + 1, "the same one again: the index alone");
    g_http.status = 503;
    CHECK(step() == RETRY_S && g_map && strcmp(s_state, "error") == 0, "a failure keeps it, and tries sooner");
    g_now += RAIN_OLD_S;
    step();
    CHECK(!g_map && !s_frame, "until it is old");
    g_http.status = 200;
    asked = g_http.requests;
    step();
    CHECK(!g_map && g_http.requests == asked + 1 && strcmp(s_state, "error") == 0, "an old one isn't shown, nor its tiles asked for, though it is the newest");
    g_now = 1798714500;

    printf("Changes\n");
    miss(51.5, -0.1, 0, 0, &level);
    g_tile_px = 256;
    rain_refresh();
    step();
    CHECK(!g_map, "a tile of another size is refused, and the old centre's picture gone");
    g_tile_px = TILE_PX;
    step();
    CHECK(g_map && strcmp(s_state, "ok") == 0, "then it comes");
    g_set.show_rain = false;
    rain_refresh();
    CHECK(step() == 0 && !g_map && !s_frame, "turned off, it goes");
    return fake_done();
}
