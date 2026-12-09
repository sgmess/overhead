#include "weather.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "geo.h"
#include "net.h"
#include "settings.h"

static const char *TAG = "weather";

#define API "https://aviationweather.gov/api/data/metar"
#define AIRPORT_API "https://aviationweather.gov/api/data/airport" // the station's runways
#define RESP_MAX (32 * 1024) // a few stations' METARs, ~500 bytes each
#define RETRY_S 120          // after a failed request

// The runway in use: aircraft within RUNWAY_NM of the station, below
// RUNWAY_AGL_FT above it, climbing or descending, seen in the last
// SAMPLE_KEEP_US.
// Each one's track where it came nearest: on short final, or just after
// lifting off, before a departure turns (at Stansted, 22's departures were
// 20 degrees round by 4 nm, which made them 24 and 25)
#define RUNWAY_NM 6.0
#define RUNWAY_AGL_FT 3000
#define RUNWAY_VS_FPM 300
#define SAMPLES 16
#define SAMPLE_KEEP_US (20 * 60 * 1000000LL)
// Each track is a vote for the station's runway nearest it within
// RUNWAY_SNAP_DEG, so only one that is there: the runway with at least two,
// and more than half of them. Until the runways come, the tracks' mean,
// rounded, when they agree this closely (the mean resultant length)
#define RUNWAY_AGREE 0.85
#define RUNWAYS 8
#define RUNWAY_SNAP_DEG 30

typedef struct {
    int16_t deg;   // the low end's true heading
    uint8_t lo, hi; // the numbers at each end: 9 and 27 for 09L/27R
} runway_t;

typedef struct {
    char hex[8];
    float track;
    float d2;           // its distance from the station then, squared, in nm
    int64_t seen_us;    // when it was last seen, nearer or not
} sample_t;

typedef struct {
    char data[RESP_MAX];
    size_t len;
    bool overflow;
} resp_t;

static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;
static resp_t *s_resp; // PSRAM
// Under s_lock
static weather_t s_wx;
static double s_st_lat, s_st_lon; // the station
static int s_st_elev_ft;
static bool s_st_known;
static sample_t *s_arr, *s_dep; // SAMPLES each, in PSRAM: static internal RAM is short
static runway_t s_rwy[RUNWAYS];
static int s_n_rwy;
static char s_rwy_for[5]; // the station they are for; empty until they come

static esp_err_t on_http_event(esp_http_client_event_t *evt)
{
    resp_t *r = evt->user_data;
    if (evt->event_id != HTTP_EVENT_ON_DATA || r->overflow) return ESP_OK;
    if (r->len + evt->data_len >= sizeof(r->data)) {
        r->overflow = true;
        return ESP_OK;
    }
    memcpy(r->data + r->len, evt->data, evt->data_len);
    r->len += evt->data_len;
    r->data[r->len] = '\0';
    return ESP_OK;
}

static const char *str(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) && v->valuestring ? v->valuestring : "";
}

// o's key when it is a number from lo to hi
static bool num(const cJSON *o, const char *key, double lo, double hi, double *out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    if (!cJSON_IsNumber(v) || !isfinite(v->valuedouble) || v->valuedouble < lo || v->valuedouble > hi) return false;
    *out = v->valuedouble;
    return true;
}

// GET url into s_resp, parsed; NULL when it failed
static cJSON *get(const char *url)
{
    s_resp->len = 0;
    s_resp->overflow = false;
    esp_http_client_config_t cfg = {
        .url = url,
        .event_handler = on_http_event,
        .user_data = s_resp,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 15000,
        .user_agent = "overhead-radar/1.0 (+https://github.com/sgmess/overhead)",
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return NULL;
    const esp_err_t err = esp_http_client_perform(c);
    const int status = esp_http_client_get_status_code(c);
    esp_http_client_cleanup(c);
    // No data for a valid request (no station there, an unknown one) is 204
    if (err == ESP_OK && status == 204) return cJSON_CreateArray();
    if (err != ESP_OK || status != 200 || s_resp->overflow) {
        ESP_LOGW(TAG, "%s: %s, HTTP %d%s", url, esp_err_to_name(err), status, s_resp->overflow ? ", too big" : "");
        return NULL;
    }
    return cJSON_ParseWithLength(s_resp->data, s_resp->len);
}

// One METAR into the weather, and where its station is
static bool parse(const cJSON *m, weather_t *w, double *lat, double *lon, int *elev_ft)
{
    const char *id = str(m, "icaoId");
    if (!id[0] || strlen(id) > 4) return false;
    *w = (weather_t){.valid = true};
    strlcpy(w->station, id, sizeof(w->station));
    // "London/Heathrow Intl, EN, GB": the name alone
    strlcpy(w->name, str(m, "name"), sizeof(w->name));
    char *comma = strchr(w->name, ',');
    if (comma) *comma = '\0';
    strlcpy(w->raw, str(m, "rawOb"), sizeof(w->raw));
    double v;
    if (num(m, "obsTime", 1e9, 4e9, &v)) w->obs = (time_t)v;
    const cJSON *wdir = cJSON_GetObjectItemCaseSensitive(m, "wdir");
    double spd = 0;
    num(m, "wspd", 0, 300, &spd);
    w->wind_kt = (int)lround(spd);
    if (num(m, "wgst", 0, 300, &v)) w->gust_kt = (int)lround(v);
    if (cJSON_IsString(wdir)) {
        w->wind_dir = WIND_VARIABLE; // "VRB"
    } else if (num(m, "wdir", 0, 360, &v)) {
        w->wind_dir = (int)lround(v);
    } else {
        w->wind_dir = WIND_VARIABLE;
    }
    if (w->wind_kt == 0) w->wind_dir = WIND_CALM;
    double t, d;
    if (num(m, "temp", -90, 60, &t) && num(m, "dewp", -90, 60, &d)) {
        w->has_temp = true;
        w->temp_c = (int)lround(t);
        w->dew_c = (int)lround(d);
    }
    if (num(m, "altim", 850, 1100, &v)) w->qnh = (int)lround(v);
    if (!num(m, "lat", -90, 90, lat) || !num(m, "lon", -180, 180, lon)) return false;
    *elev_ft = num(m, "elev", -500, 6000, &v) ? (int)lround(v * 3.28084) : 0;
    return true;
}

// The METAR from the station nearest (lat, lon), looking further out if
// none is near; or from station when one is set. What came, into w.
static bool fetch(const char *station, double lat, double lon, weather_t *w, double *st_lat, double *st_lon,
                  int *elev_ft)
{
    char url[160];
    for (int pass = 0; pass < 2; pass++) {
        if (station[0]) {
            if (pass) break;
            snprintf(url, sizeof(url), API "?ids=%s&format=json", station);
        } else {
            const double dlat = pass ? 1.2 : 0.4, dlon = dlat / fmax(cos(lat * M_PI / 180), 0.2);
            snprintf(url, sizeof(url), API "?bbox=%.3f,%.3f,%.3f,%.3f&format=json", lat - dlat, lon - dlon,
                     lat + dlat, lon + dlon);
        }
        cJSON *root = get(url);
        if (!root) return false;
        double best = INFINITY;
        const cJSON *m;
        cJSON_ArrayForEach(m, root)
        {
            weather_t c;
            double clat, clon;
            int celev;
            if (!cJSON_IsObject(m) || !parse(m, &c, &clat, &clon, &celev)) continue;
            const double dx = lon_diff(clon, lon) * cos(lat * M_PI / 180), dy = clat - lat;
            const double d = dx * dx + dy * dy;
            if (d < best) {
                best = d;
                *w = c;
                *st_lat = clat;
                *st_lon = clon;
                *elev_ft = celev;
            }
        }
        cJSON_Delete(root);
        if (isfinite(best)) return true;
    }
    snprintf(w->detail, sizeof(w->detail), station[0] ? "No METAR from %s" : "No station reporting nearby", station);
    return false;
}

// station's runways into rw: how many (none for a station that isn't an
// airfield), or -1 when the fetch failed
static int fetch_runways(const char *station, runway_t rw[RUNWAYS])
{
    char url[96];
    snprintf(url, sizeof(url), AIRPORT_API "?ids=%s&format=json", station);
    cJSON *root = get(url);
    if (!root) return -1;
    int n = 0;
    const cJSON *r;
    cJSON_ArrayForEach(r, cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(root, 0), "runways"))
    {
        // "09L/27R", and its alignment, true; "H1" is a helipad
        char *end;
        const char *id = str(r, "id");
        const long lo = strtol(id, &end, 10);
        const char *slash = strchr(end, '/');
        const long hi = slash ? strtol(slash + 1, NULL, 10) : 0;
        if (n == RUNWAYS || lo < 1 || lo > 36 || hi < 1 || hi > 36) continue;
        double deg;
        if (!num(r, "alignment", 0, 360, &deg)) deg = lo * 10; // magnetic, but near enough
        // Which end it is: the one within 90 degrees of the low end's number
        if (fabs(remainder(deg - lo * 10, 360)) > 90) deg += 180;
        rw[n++] = (runway_t){.deg = (int16_t)fmod(deg, 360), .lo = (uint8_t)lo, .hi = (uint8_t)hi};
    }
    cJSON_Delete(root);
    return n;
}

// What was last asked for: the station set, or for the nearest, the centre
static char s_asked[48];

// Forget the station: its weather and its runway samples. With the lock held.
static void forget_station(void)
{
    s_wx = (weather_t){0};
    s_st_known = false;
    memset(s_arr, 0, SAMPLES * sizeof(*s_arr));
    memset(s_dep, 0, SAMPLES * sizeof(*s_dep));
    s_n_rwy = 0;
    s_rwy_for[0] = '\0';
}

// One fetch for the settings s; whether a METAR came
static bool update(const settings_t *s)
{
    // Another station, or the nearest to another centre: the old one's
    // weather mustn't stand in for it, even if this fetch fails
    char asked[sizeof(s_asked)];
    if (s->wx_station[0]) {
        snprintf(asked, sizeof(asked), "%s", s->wx_station);
    } else {
        snprintf(asked, sizeof(asked), "near %.3f %.3f", s->lat, s->lon);
    }
    if (strcmp(asked, s_asked) != 0) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        forget_station();
        xSemaphoreGive(s_lock);
        strlcpy(s_asked, asked, sizeof(s_asked));
    }
    weather_t w = {0};
    double lat = 0, lon = 0;
    int elev = 0;
    const bool ok = fetch(s->wx_station, s->lat, s->lon, &w, &lat, &lon, &elev);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (ok) {
        // The nearest can change too: a new station's runway samples are
        // another airfield's
        const bool same = s_st_known && strcmp(w.station, s_wx.station) == 0;
        if (!same) {
            memset(s_arr, 0, SAMPLES * sizeof(*s_arr));
            memset(s_dep, 0, SAMPLES * sizeof(*s_dep));
            s_n_rwy = 0;
            s_rwy_for[0] = '\0';
        }
        w.landing = same ? s_wx.landing : 0;
        w.departing = same ? s_wx.departing : 0;
        s_wx = w;
        s_st_lat = lat;
        s_st_lon = lon;
        s_st_elev_ft = elev;
        s_st_known = true;
        ESP_LOGI(TAG, "%s", s_wx.raw);
    } else if (!s_wx.valid) {
        strlcpy(s_wx.detail, w.detail[0] ? w.detail : "No answer from aviationweather.gov", sizeof(s_wx.detail));
    }
    const bool need_rwy = ok && strcmp(s_rwy_for, w.station) != 0;
    xSemaphoreGive(s_lock);

    // The station's runways, once; a failure tries again with the next METAR
    if (need_rwy) {
        runway_t rw[RUNWAYS];
        const int n = fetch_runways(w.station, rw);
        ESP_LOGI(TAG, "%s: %d runways", w.station, n);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (n >= 0 && strcmp(s_wx.station, w.station) == 0) {
            memcpy(s_rwy, rw, n * sizeof(*rw));
            s_n_rwy = n;
            strlcpy(s_rwy_for, w.station, sizeof(s_rwy_for));
        }
        xSemaphoreGive(s_lock);
    }
    return ok;
}

static void weather_task(void *arg)
{
    settings_t *s = arg; // too big for its stack; in PSRAM
    for (;;) {
        settings_copy(s);
        bool ok = false;
        if (!s->show_weather) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            forget_station();
            xSemaphoreGive(s_lock);
            s_asked[0] = '\0';
        } else if (net_is_connected()) {
            ok = update(s);
        }
        const int wait_s = ok || !s->show_weather ? WEATHER_EVERY_S : net_is_connected() ? RETRY_S : 10;
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_s * 1000));
    }
}

void weather_start(void)
{
    s_resp = heap_caps_malloc(sizeof(resp_t), MALLOC_CAP_SPIRAM);
    s_arr = heap_caps_calloc(SAMPLES, sizeof(sample_t), MALLOC_CAP_SPIRAM);
    s_dep = heap_caps_calloc(SAMPLES, sizeof(sample_t), MALLOC_CAP_SPIRAM);
    settings_t *set = heap_caps_malloc(sizeof(settings_t), MALLOC_CAP_SPIRAM); // the task's copy
    SemaphoreHandle_t lock = xSemaphoreCreateMutex();
    if (s_resp && s_arr && s_dep && set && lock) {
        s_lock = lock; // before the task: it takes it at once
        // TLS and the request are on the heap; this is call depth, as for route.c
        if (xTaskCreateWithCaps(weather_task, "weather", 8192, set, 2, &s_task, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) ==
                pdPASS ||
            xTaskCreate(weather_task, "weather", 8192, set, 2, &s_task) == pdPASS) {
            return;
        }
    }
    // Nothing started: s_lock unset, weather_get() says nothing and
    // weather_traffic() does nothing
    ESP_LOGE(TAG, "not started: no memory");
    s_lock = NULL;
    s_task = NULL;
    if (lock) vSemaphoreDelete(lock);
    heap_caps_free(set);
    heap_caps_free(s_resp);
    heap_caps_free(s_arr);
    heap_caps_free(s_dep);
    s_resp = NULL;
    s_arr = s_dep = NULL;
}

void weather_refresh(void)
{
    if (s_task) xTaskNotifyGive(s_task);
}

void weather_get(weather_t *out)
{
    *out = (weather_t){0};
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_wx;
    xSemaphoreGive(s_lock);
}

// ---------------------------------------------------------------- the runway

// a's track d2 from the station into ring: one sample an aircraft, its
// track where it came nearest, or over the one seen longest ago
static void sample(sample_t ring[SAMPLES], const aircraft_t *a, float d2, int64_t now)
{
    sample_t *slot = &ring[0];
    for (int k = 0; k < SAMPLES; k++) {
        if (strcmp(ring[k].hex, a->hex) == 0) {
            slot = &ring[k];
            if (now - slot->seen_us <= SAMPLE_KEEP_US && slot->d2 < d2) {
                slot->seen_us = now; // still here: its nearest still counts
                return;
            }
            break;
        }
        if (ring[k].seen_us < slot->seen_us) slot = &ring[k];
    }
    strlcpy(slot->hex, a->hex, sizeof(slot->hex));
    slot->d2 = d2;
    slot->track = a->track_deg;
    slot->seen_us = now;
}

// The runway along a track of deg true: the station's nearest it
// within RUNWAY_SNAP_DEG, or 0; until they come, the track rounded
static int runway_along(double deg)
{
    if (!s_rwy_for[0] || !s_n_rwy) {
        const int r = (int)lround(fmod(deg + 360, 360) / 10);
        return r == 0 ? 36 : r;
    }
    int best = 0;
    double best_off = RUNWAY_SNAP_DEG;
    for (int k = 0; k < s_n_rwy; k++) {
        const double lo_off = fabs(remainder(deg - s_rwy[k].deg, 360)), hi_off = 180 - lo_off;
        if (lo_off <= best_off) {
            best_off = lo_off;
            best = s_rwy[k].lo;
        }
        if (hi_off <= best_off) {
            best_off = hi_off;
            best = s_rwy[k].hi;
        }
    }
    return best;
}

// The runway the recent samples agree on, 1..36, or 0
static int runway(const sample_t ring[SAMPLES], int64_t now)
{
    if (s_rwy_for[0] && s_n_rwy) {
        // A vote each for the runway along its track. One along none, a
        // light aircraft crossing, isn't using one.
        int votes[37] = {0}, n = 0, best = 0;
        for (int k = 0; k < SAMPLES; k++) {
            if (!ring[k].hex[0] || now - ring[k].seen_us > SAMPLE_KEEP_US) continue;
            const int r = runway_along(ring[k].track);
            if (!r) continue;
            votes[r]++;
            n++;
            if (votes[r] > votes[best]) best = r;
        }
        return votes[best] >= 2 && 2 * votes[best] > n ? best : 0;
    }
    double sx = 0, sy = 0;
    int n = 0;
    for (int k = 0; k < SAMPLES; k++) {
        if (!ring[k].hex[0] || now - ring[k].seen_us > SAMPLE_KEEP_US) continue;
        const double t = ring[k].track * M_PI / 180;
        sx += sin(t);
        sy += cos(t);
        n++;
    }
    if (n < 2 || hypot(sx, sy) / n < RUNWAY_AGREE) return 0;
    return runway_along(atan2(sx, sy) * 180 / M_PI);
}

void weather_traffic(const aircraft_t *list, int n)
{
    if (!s_lock) return;
    const int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_st_known) {
        const double coslat = cos(s_st_lat * M_PI / 180);
        for (int i = 0; i < n; i++) {
            const aircraft_t *a = &list[i];
            if (a->on_ground || a->alt_ft == AC_ALT_UNKNOWN || a->track_deg < 0 || a->gs_kt < 80 || a->gs_kt > 250) {
                continue;
            }
            if (a->alt_ft - s_st_elev_ft > RUNWAY_AGL_FT || abs(a->vs_fpm) < RUNWAY_VS_FPM) continue;
            const double dx = lon_diff(a->lon, s_st_lon) * 60 * coslat, dy = (a->lat - s_st_lat) * 60;
            const double d2 = dx * dx + dy * dy;
            if (d2 > RUNWAY_NM * RUNWAY_NM) continue;
            sample(a->vs_fpm < 0 ? s_arr : s_dep, a, (float)d2, now);
        }
        s_wx.landing = runway(s_arr, now);
        s_wx.departing = runway(s_dep, now);
    }
    xSemaphoreGive(s_lock);
}
