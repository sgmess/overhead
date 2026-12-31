#include "rain.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "geo.h"
#include "net.h"
#include "radar_ui.h"
#include "settings.h"
#include "third_party/stb_image.h"

static const char *TAG = "rain";

#define API "https://api.librewxr.net"
#define TILE_PX 512
// Scheme 255, "raw": grey, (dBZ + 32) * 2, with nothing under 10 dBZ. The
// coloured schemes are RGBA, several times the size. Unsmoothed: the scope
// blends between cells itself.
#define TILE_STYLE "255/0_0"
#define RAW_ZERO 64          // 0 dBZ
#define ZOOM 6               // 750 m a pixel at 52 N; the European radars' own is 1 km
#define RESP_MAX (320 * 1024) // a tile is 40-60 KB, and 256 KB if it didn't compress at all
#define CHECK_S (5 * 60)     // for a new picture; the index alone, 2 KB
#define RETRY_S (2 * 60)     // after a failed request
#define PATH_MAX_LEN 48

typedef struct {
    uint8_t *data;
    size_t len;
    bool overflow;
} resp_t;

static TaskHandle_t s_task;
static resp_t s_resp; // the task's alone; its data only during an update
static const char *volatile s_state = "off";
static volatile time_t s_frame; // the picture the radar has; 0 for none
static volatile bool s_refetch; // what the radar has is for other settings

static esp_err_t on_http_event(esp_http_client_event_t *evt)
{
    resp_t *r = evt->user_data;
    if (evt->event_id != HTTP_EVENT_ON_DATA || r->overflow) return ESP_OK;
    if (r->len + evt->data_len > RESP_MAX) {
        r->overflow = true;
        return ESP_OK;
    }
    memcpy(r->data + r->len, evt->data, evt->data_len);
    r->len += evt->data_len;
    return ESP_OK;
}

// GET url into s_resp, on the connection c holds
static bool get(esp_http_client_handle_t c, const char *url)
{
    s_resp.len = 0;
    s_resp.overflow = false;
    if (esp_http_client_set_url(c, url) != ESP_OK) return false;
    const esp_err_t err = esp_http_client_perform(c);
    const int status = esp_http_client_get_status_code(c);
    if (err == ESP_OK && status == 200 && !s_resp.overflow) return true;
    ESP_LOGW(TAG, "%s, HTTP %d%s", esp_err_to_name(err), status, s_resp.overflow ? ", too big" : "");
    return false;
}

// The newest observed picture in the index in s_resp: its time, or 0, and
// the path of its tiles
static time_t newest(char path[PATH_MAX_LEN])
{
    cJSON *root = cJSON_ParseWithLength((const char *)s_resp.data, s_resp.len);
    const cJSON *past = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(root, "radar"), "past");
    const cJSON *f;
    double best = 0;
    cJSON_ArrayForEach(f, past)
    {
        const cJSON *t = cJSON_GetObjectItemCaseSensitive(f, "time");
        const cJSON *p = cJSON_GetObjectItemCaseSensitive(f, "path");
        if (!cJSON_IsNumber(t) || !(t->valuedouble > best && t->valuedouble < 4e9)) continue;
        // It goes into a URL
        if (!cJSON_IsString(p) || p->valuestring[0] != '/' || strlen(p->valuestring) >= PATH_MAX_LEN ||
            strspn(p->valuestring, "/abcdefghijklmnopqrstuvwxyz0123456789_-") != strlen(p->valuestring)) {
            continue;
        }
        best = t->valuedouble;
        strcpy(path, p->valuestring);
    }
    cJSON_Delete(root);
    return (time_t)best;
}

// Where each column and row of a picture around (lat, lon) falls on the
// whole world's pixels at the zoom returned: projected as the scope does the
// traffic, so the two agree. Each depends on the one coordinate only.
static int project(double lat, double lon, int gx[RAIN_N], int gy[RAIN_N])
{
    const double coslat = fmax(cos(lat * M_PI / 180), 0.02);
    // No more than two tiles' width, so three across at most: further out
    // towards the poles, where Mercator stretches
    int z = ZOOM;
    while (z > 0 && 2 * 360 * 60 * coslat / (1 << z) < RAIN_N * RAIN_CELL_NM) z--;
    const int world = TILE_PX << z;
    for (int i = 0; i < RAIN_N; i++) {
        const double nm = (i - (RAIN_N - 1) / 2.0) * RAIN_CELL_NM; // east, and south
        const double x = (lon + nm / (60 * coslat) + 180) / 360;
        gx[i] = (int)((x - floor(x)) * world) % world;
        const double phi = fmax(fmin(lat - nm / 60, 85), -85) * M_PI / 180;
        const int y = (int)((1 - asinh(tan(phi)) / M_PI) / 2 * world);
        gy[i] = y < 0 ? 0 : y >= world ? world - 1 : y;
    }
    return z;
}

// The end of the run of cells from i that are on one tile
static int run_end(const int g[RAIN_N], int i)
{
    const int tile = g[i] / TILE_PX;
    while (i < RAIN_N && g[i] / TILE_PX == tile) i++;
    return i;
}

// Every tile of the picture at path into map
static bool fetch_tiles(esp_http_client_handle_t c, const char *path, rain_map_t *map)
{
    int gx[RAIN_N], gy[RAIN_N];
    const int z = project(map->lat, map->lon, gx, gy);
    char url[sizeof(API) + PATH_MAX_LEN + 48];
    for (int r0 = 0, r1; r0 < RAIN_N; r0 = r1) {
        r1 = run_end(gy, r0);
        for (int c0 = 0, c1; c0 < RAIN_N; c0 = c1) {
            c1 = run_end(gx, c0);
            snprintf(url, sizeof(url), API "%s/%d/%d/%d/%d/" TILE_STYLE ".png", path, TILE_PX, z, gx[c0] / TILE_PX,
                     gy[r0] / TILE_PX);
            if (!get(c, url)) return false;
            int w = 0, h = 0, comp;
            // Its size first: what comes decides how much is allocated
            if (!stbi_info_from_memory(s_resp.data, (int)s_resp.len, &w, &h, &comp) || w != TILE_PX || h != TILE_PX) {
                ESP_LOGW(TAG, "not a %d px tile: %d x %d", TILE_PX, w, h);
                return false;
            }
            uint8_t *px = stbi_load_from_memory(s_resp.data, (int)s_resp.len, &w, &h, &comp, 1);
            if (!px) {
                ESP_LOGW(TAG, "can't decode a tile: %s", stbi_failure_reason());
                return false;
            }
            for (int r = r0; r < r1; r++) {
                const uint8_t *row = px + (gy[r] % TILE_PX) * TILE_PX;
                for (int k = c0; k < c1; k++) {
                    const uint8_t v = row[gx[k] % TILE_PX];
                    map->v[r][k] = v > RAW_ZERO ? v - RAW_ZERO : 0;
                }
            }
            stbi_image_free(px);
        }
    }
    return true;
}

// Give map to the radar, or with NULL take the one it has away. The centre
// may have moved during the fetch, or the layer been turned off: then not.
static void show(rain_map_t *map)
{
    board_lock();
    const settings_t *s = settings();
    const bool current = !map || (s->show_rain && s->lat == map->lat && s->lon == map->lon);
    if (current) {
        s_frame = map ? map->frame : 0;
        radar_ui_set_rain(map); // the radar owns it now
    }
    board_unlock();
    if (!current) heap_caps_free(map);
}

// Look for a picture newer than the one shown, and show it. False when a
// request failed.
static bool update(double lat, double lon)
{
    bool ok = false;
    rain_map_t *map = NULL;
    esp_http_client_handle_t c = NULL;
    s_resp.data = heap_caps_malloc(RESP_MAX, MALLOC_CAP_SPIRAM);
    if (!s_resp.data) goto out;
    esp_http_client_config_t cfg = {
        .url = API,
        .event_handler = on_http_event,
        .user_data = &s_resp,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 15000,
        .user_agent = "overhead-radar/1.0 (+https://github.com/sgmess/overhead)",
    };
    c = esp_http_client_init(&cfg);
    if (!c || !get(c, API "/public/weather-maps.json")) goto out;
    char path[PATH_MAX_LEN];
    const time_t frame = newest(path);
    if (!frame) {
        ESP_LOGW(TAG, "no pictures in the index");
        goto out;
    }
    if (time(NULL) - frame > RAIN_OLD_S) {
        ESP_LOGW(TAG, "the newest picture is old");
        goto out;
    }
    if (frame == s_frame) {
        ok = true;
        goto out;
    }
    map = heap_caps_malloc(sizeof(*map), MALLOC_CAP_SPIRAM);
    if (!map) goto out;
    map->lat = lat;
    map->lon = lon;
    map->frame = frame;
    if (!fetch_tiles(c, path, map)) goto out;
    ESP_LOGI(TAG, "picture of %lld", (long long)frame);
    show(map);
    map = NULL;
    ok = true;
out:
    if (c) esp_http_client_cleanup(c);
    heap_caps_free(map);
    heap_caps_free(s_resp.data);
    s_resp.data = NULL;
    return ok;
}

// One turn of the task: how many seconds until the next, or 0 for not until
// something changes
static int step(void)
{
    board_lock();
    const bool on = settings()->show_rain;
    const double lat = settings()->lat, lon = settings()->lon;
    board_unlock();
    if (s_refetch) {
        s_refetch = false;
        show(NULL);
    }
    if (!on) {
        s_state = "off";
        return 0;
    }
    if (!s_frame) s_state = "loading";
    const bool connected = net_is_connected();
    const bool ok = connected && update(lat, lon);
    // Rain moves: an old picture, with the fetches failing or the service
    // stuck on it, is worse than none
    if (s_frame && time(NULL) - s_frame > RAIN_OLD_S) show(NULL);
    if (connected) s_state = ok && s_frame ? "ok" : "error";
    return !connected ? 10 : ok ? CHECK_S : RETRY_S;
}

static void rain_task(void *arg)
{
    for (;;) {
        const int wait_s = step();
        if (wait_s) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_s * 1000));
        } else {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        }
    }
}

void rain_start(void)
{
    // stb_image's inflate and the projection keep about 14 KB on the stack
    if (xTaskCreateWithCaps(rain_task, "rain", 24 * 1024, NULL, 2, &s_task, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) !=
        pdPASS) {
        s_task = NULL;
        ESP_LOGE(TAG, "not started: no memory");
    }
}

void rain_refresh(void)
{
    s_refetch = true;
    if (s_task) xTaskNotifyGive(s_task);
}

void rain_get_status(rain_status_t *out)
{
    *out = (rain_status_t){.state = s_state, .frame = s_frame};
}
