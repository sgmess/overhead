// main/sources/weather.c on the PC: reading METARs, choosing the nearest
// station, and the runway in use from the traffic.

#include "fake.h"
#include "weather.c"

#include <math.h>
#include <stdlib.h>

// As aviationweather.gov sent them on 23 Oct 2026, the first trimmed
static const char NEAR[] =
    "[{\"icaoId\":\"EGLL\",\"obsTime\":1792786800,\"temp\":9,\"dewp\":4,\"wdir\":280,\"wspd\":17,"
    "\"altim\":1008,\"rawOb\":\"METAR EGLL 232020Z AUTO 28017KT 9999 NCD 09/04 Q1008\",\"lat\":51.477,"
    "\"lon\":-0.461,\"elev\":26,\"name\":\"London/Heathrow Intl, EN, GB\"},"
    "{\"icaoId\":\"EGLC\",\"obsTime\":1792786800,\"temp\":10,\"dewp\":4,\"wdir\":\"VRB\",\"wspd\":3,\"wgst\":15,"
    "\"altim\":1007,\"rawOb\":\"METAR EGLC 232020Z VRB03G15KT\",\"lat\":51.505,\"lon\":0.055,\"elev\":5,"
    "\"name\":\"London City Arpt, EN, GB\"},"
    "{\"icaoId\":\"EGWU\",\"wdir\":0,\"wspd\":0,\"lat\":51.549,\"lon\":-0.417,\"name\":\"Northolt, EN, GB\"},"
    "{\"icaoId\":\"BADX\",\"lat\":1e999,\"lon\":0}]";

// Runways as aviationweather.gov's airport data sent them on 8 Dec 2026,
// trimmed; San Francisco's alignments are true, its variation 14E
static const char EGSS_RWY[] =
    "[{\"icaoId\":\"EGSS\",\"magdec\":\"0\",\"runways\":[{\"id\":\"04/22\",\"alignment\":42}]}]";
static const char KSFO_RWY[] =
    "[{\"icaoId\":\"KSFO\",\"magdec\":\"14E\",\"runways\":["
    "{\"id\":\"01L/19R\",\"alignment\":28},{\"id\":\"01R/19L\",\"alignment\":28},"
    "{\"id\":\"10L/28R\",\"alignment\":118},{\"id\":\"10R/28L\",\"alignment\":118},"
    "{\"id\":\"H1\",\"alignment\":0},{\"id\":\"28/10\",\"alignment\":298},{\"id\":\"36/18\"}]}]";

static aircraft_t ac(const char *hex, double lat, double lon, int alt, float track, int vs)
{
    aircraft_t a = {.lat = lat, .lon = lon, .alt_ft = alt, .track_deg = track, .vs_fpm = vs, .gs_kt = 150};
    strcpy(a.hex, hex);
    return a;
}

int main(void)
{
    s_resp = malloc(sizeof(*s_resp));
    s_arr = calloc(SAMPLES, sizeof(*s_arr));
    s_dep = calloc(SAMPLES, sizeof(*s_dep));
    s_lock = xSemaphoreCreateMutex();
    weather_t w;
    double lat, lon;
    int elev;

    printf("Reading METARs\n");
    g_http = (struct fake_http){.body = NEAR, .status = 200};
    CHECK(fetch("", 51.47, -0.45, &w, &lat, &lon, &elev) && strcmp(w.station, "EGLL") == 0,
          "the nearest to Heathrow: %s", w.station);
    CHECK(strcmp(w.name, "London/Heathrow Intl") == 0 && w.wind_dir == 280 && w.wind_kt == 17 && !w.gust_kt &&
              w.has_temp && w.temp_c == 9 && w.qnh == 1008 && elev == 85,
          "wind %d/%d, %d C, Q%d, %d ft", w.wind_dir, w.wind_kt, w.temp_c, w.qnh, elev);
    CHECK(fetch("", 51.51, 0.06, &w, &lat, &lon, &elev) && strcmp(w.station, "EGLC") == 0 &&
              w.wind_dir == WIND_VARIABLE && w.wind_kt == 3 && w.gust_kt == 15,
          "London City: variable %d, gusting %d", w.wind_kt, w.gust_kt);
    CHECK(fetch("", 51.55, -0.42, &w, &lat, &lon, &elev) && strcmp(w.station, "EGWU") == 0 &&
              w.wind_dir == WIND_CALM && !w.has_temp && !w.qnh,
          "Northolt: calm, no temperature or pressure");
    CHECK(strstr(g_http.last_url, "bbox=") != NULL, "nearest: asked by area");
    fetch("EGLL", 0, 0, &w, &lat, &lon, &elev);
    CHECK(strstr(g_http.last_url, "ids=EGLL") != NULL, "a set station: asked by name");
    g_http = (struct fake_http){.body = "[]", .status = 200};
    CHECK(!fetch("", 0, 0, &w, &lat, &lon, &elev) && strstr(w.detail, "No station"), "none near: %s", w.detail);
    g_http = (struct fake_http){.status = 500};
    CHECK(!fetch("EGLL", 0, 0, &w, &lat, &lon, &elev), "an error: none");
    // aviationweather.gov answers a valid request with no data with 204
    g_http = (struct fake_http){.status = 204};
    CHECK(!fetch("", 40.2, -29.7, &w, &lat, &lon, &elev) && g_http.requests == 2 && strstr(w.detail, "No station"),
          "none near, by 204: looked further out (%d requests), then %s", g_http.requests, w.detail);
    g_http = (struct fake_http){.status = 204};
    CHECK(!fetch("ZZZZ", 0, 0, &w, &lat, &lon, &elev) && strstr(w.detail, "No METAR from ZZZZ"), "an unknown station: %s",
          w.detail);

    printf("Changing station (the second review)\n");
    settings_t set = {.show_weather = true, .lat = 51.47, .lon = -0.45};
    strcpy(set.wx_station, "EGLL");
    g_http = (struct fake_http){.body = NEAR, .status = 200};
    CHECK(update(&set) && strcmp(s_wx.station, "EGLL") == 0, "EGLL");
    s_wx.landing = 27; // as the traffic left it
    strcpy(set.wx_station, "EGKK");
    g_http = (struct fake_http){.status = 500};
    CHECK(!update(&set) && !s_wx.valid && s_wx.detail[0] && !s_wx.landing,
          "a new station that fails: not the old one's weather, but \"%s\"", s_wx.detail);
    g_http = (struct fake_http){.body = NEAR, .status = 200};
    strcpy(set.wx_station, "EGLL");
    update(&set);
    s_wx.landing = 27;
    set.wx_station[0] = '\0'; // the nearest, which is London City from there
    set.lat = 51.51;
    set.lon = 0.06;
    CHECK(update(&set) && strcmp(s_wx.station, "EGLC") == 0 && !s_wx.landing,
          "a new station that comes: not the old one's runway (%d)", s_wx.landing);
    g_http = (struct fake_http){.status = 500};
    CHECK(!update(&set) && s_wx.valid && strcmp(s_wx.station, "EGLC") == 0,
          "the same station failing once: its last report stays");

    printf("The runway in use\n");
    s_st_known = true;
    s_st_lat = 51.477;
    s_st_lon = -0.461;
    s_st_elev_ft = 85;
    // Landing west: east of the airfield, descending, heading 270ish
    aircraft_t list[] = {ac("400001", 51.47, -0.38, 1800, 268, -700), ac("400002", 51.47, -0.35, 2500, 271, -800),
                         // Taking off west: climbing out beyond it
                         ac("400003", 51.48, -0.52, 1500, 272, 2000), ac("400004", 51.48, -0.53, 2200, 270, 1800),
                         // Ignored: too high, too far, on the ground, level
                         ac("400005", 51.47, -0.40, 6000, 90, -700), ac("400006", 51.9, -0.4, 1500, 90, -700),
                         ac("400007", 51.47, -0.45, 1500, 90, 0)};
    list[6].on_ground = false;
    g_now_us = 1000000000;
    weather_traffic(list, 1);
    CHECK(s_wx.landing == 0, "one arrival isn't enough");
    weather_traffic(list, 7);
    CHECK(s_wx.landing == 27 && s_wx.departing == 27, "landing %02d, departing %02d", s_wx.landing, s_wx.departing);
    // The departures turn right as they climb away: still runway 27, from
    // their tracks where they lifted off (it was 30 from the newest)
    aircraft_t turned[] = {ac("400003", 51.49, -0.58, 2800, 300, 1500), ac("400004", 51.50, -0.57, 2900, 305, 1500)};
    weather_traffic(turned, 2);
    CHECK(s_wx.departing == 27, "departures that have turned: departing %02d", s_wx.departing);
    // The wind changes: arrivals from the west now, and the old ones age out
    g_now_us += SAMPLE_KEEP_US + 1000000;
    aircraft_t east[] = {ac("400011", 51.47, -0.55, 1800, 88, -700), ac("400012", 51.47, -0.57, 2500, 92, -800)};
    weather_traffic(east, 2);
    CHECK(s_wx.landing == 9 && s_wx.departing == 0, "after the change: landing %02d, departures unknown",
          s_wx.landing);
    // Arrivals that disagree say nothing
    aircraft_t mixed[] = {ac("400021", 51.47, -0.38, 1800, 270, -700)};
    weather_traffic(mixed, 1);
    CHECK(s_wx.landing == 0, "tracks that disagree: unknown");

    printf("The station's runways\n");
    runway_t rw[RUNWAYS];
    g_http = (struct fake_http){.body = EGSS_RWY, .status = 200};
    int n = fetch_runways("EGSS", rw);
    CHECK(n == 1 && rw[0].lo == 4 && rw[0].hi == 22 && rw[0].deg == 42, "Stansted: %d, %02d/%02d at %d", n, rw[0].lo,
          rw[0].hi, rw[0].deg);
    CHECK(strstr(g_http.last_url, "airport?ids=EGSS") != NULL, "asked by name");
    g_http = (struct fake_http){.body = KSFO_RWY, .status = 200};
    n = fetch_runways("KSFO", rw);
    CHECK(n == 6 && rw[2].lo == 10 && rw[2].hi == 28 && rw[2].deg == 118,
          "San Francisco: %d, not the helipad; 10L/28R at %d", n, rw[2].deg);
    CHECK(rw[4].lo == 28 && rw[4].hi == 10 && rw[4].deg == 298, "high end first: 28/10 at %d", rw[4].deg);
    CHECK(rw[5].lo == 36 && rw[5].deg == 0, "no alignment: from its number (%d)", rw[5].deg);
    g_http = (struct fake_http){.status = 500};
    CHECK(fetch_runways("EGSS", rw) == -1, "a failure: -1, to try again");
    g_http = (struct fake_http){.body = "[]", .status = 200};
    CHECK(fetch_runways("XXXX", rw) == 0, "not an airfield: none");
    g_http = (struct fake_http){.status = 204};
    CHECK(fetch_runways("ZZZZ", rw) == 0, "none known, by 204: none, not a failure");

    printf("The runway in use, along one there\n");
    s_st_lat = 51.8857;
    s_st_lon = 0.2411;
    s_st_elev_ft = 331;
    g_http = (struct fake_http){.body = EGSS_RWY, .status = 200};
    s_n_rwy = fetch_runways("EGSS", s_rwy);
    strcpy(s_rwy_for, "EGSS");
    g_now_us += SAMPLE_KEEP_US + 1000000;
    // Off runway 22 and turning right, already 20 degrees round at their
    // nearest: 24 rounded, but Stansted has only 04/22
    aircraft_t stn[] = {ac("400031", 51.865, 0.200, 1200, 240, 2000), ac("400032", 51.868, 0.205, 1100, 246, 2200),
                        // Arrivals across the field, 08ish: along no runway
                        ac("400033", 51.880, 0.180, 1500, 80, -700), ac("400034", 51.882, 0.175, 1600, 84, -700)};
    weather_traffic(stn, 4);
    CHECK(s_wx.departing == 22, "departing %02d, not 24", s_wx.departing);
    CHECK(s_wx.landing == 0, "tracks along no runway: landing %02d, unknown", s_wx.landing);
    // Before the runways come, the track rounded
    s_rwy_for[0] = '\0';
    weather_traffic(stn, 4);
    CHECK(s_wx.departing == 24 && s_wx.landing == 8, "without them: departing %02d, landing %02d", s_wx.departing,
          s_wx.landing);
    strcpy(s_rwy_for, "EGSS");
    // A light aircraft crossing (as on 8 Dec 2026, PIPE56 at 341) doesn't
    // spoil the departures' agreement
    aircraft_t piper[] = {ac("400035", 51.900, 0.220, 900, 341, 500)};
    weather_traffic(piper, 1);
    CHECK(s_wx.departing == 22, "with one crossing: departing %02d", s_wx.departing);
    // San Francisco: 28R's true heading is 298, which rounds to 30
    s_st_lat = 37.619;
    s_st_lon = -122.375;
    s_st_elev_ft = 13;
    g_http = (struct fake_http){.body = KSFO_RWY, .status = 200};
    s_n_rwy = fetch_runways("KSFO", s_rwy);
    strcpy(s_rwy_for, "KSFO");
    g_now_us += SAMPLE_KEEP_US + 1000000;
    aircraft_t sfo[] = {ac("400041", 37.630, -122.340, 1500, 297, -700), ac("400042", 37.635, -122.330, 1800, 299, -750)};
    weather_traffic(sfo, 2);
    CHECK(s_wx.landing == 28, "San Francisco: landing %02d, not 30", s_wx.landing);

    printf("Votes, runway by runway (the sixth review)\n");
    // Two runways 50 degrees apart: tracks along each, 25 degrees either
    // side of their mean, agree closely enough to average
    s_rwy[0] = (runway_t){.deg = 90, .lo = 9, .hi = 27};
    s_rwy[1] = (runway_t){.deg = 140, .lo = 14, .hi = 32};
    s_n_rwy = 2;
    g_now_us += SAMPLE_KEEP_US + 1000000;
    aircraft_t split[] = {ac("400051", 37.615, -122.420, 1500, 90, -700),
                          ac("400052", 37.640, -122.410, 1500, 140, -700)};
    weather_traffic(split, 2);
    CHECK(s_wx.landing == 0, "one along 09, one along 14: landing %02d, unknown", s_wx.landing);
    aircraft_t third[] = {ac("400053", 37.616, -122.425, 1600, 92, -700)};
    weather_traffic(third, 1);
    CHECK(s_wx.landing == 9, "two of three along 09: landing %02d", s_wx.landing);
    aircraft_t fourth[] = {ac("400054", 37.645, -122.415, 1600, 138, -700)};
    weather_traffic(fourth, 1);
    CHECK(s_wx.landing == 0, "two and two: landing %02d, unknown", s_wx.landing);

    printf("A vote lasts while the aircraft is seen (the sixth review)\n");
    g_now_us += SAMPLE_KEEP_US + 1000000;
    // Nearest first, then farther, every five minutes for 25
    aircraft_t near2[] = {ac("400061", 37.625, -122.385, 600, 270, 1500),
                          ac("400062", 37.626, -122.386, 700, 272, 1500)};
    weather_traffic(near2, 2);
    CHECK(s_wx.departing == 27, "departing %02d", s_wx.departing);
    aircraft_t far2[] = {ac("400061", 37.660, -122.430, 2500, 200, 400),
                         ac("400062", 37.662, -122.432, 2600, 205, 400)};
    for (int i = 0; i < 5; i++) {
        g_now_us += 5 * 60 * 1000000LL;
        weather_traffic(far2, 2);
    }
    CHECK(s_wx.departing == 27, "25 minutes on, still seen: departing %02d from their nearest", s_wx.departing);
    g_now_us += SAMPLE_KEEP_US + 1000000;
    weather_traffic(far2, 0);
    CHECK(s_wx.departing == 0, "gone for longer than that: departing %02d", s_wx.departing);

    printf("Fetching them with the METAR\n");
    forget_station();
    s_asked[0] = '\0';
    strcpy(set.wx_station, "EGLL");
    set.lat = 51.47; // the fake sends every station: the nearest of them is the one
    set.lon = -0.45;
    g_http = (struct fake_http){.body = NEAR, .status = 200};
    CHECK(update(&set) && strcmp(s_rwy_for, "EGLL") == 0 && s_n_rwy == 0 && strstr(g_http.last_url, "airport?ids=EGLL"),
          "after the METAR, its runways asked for (%s)", g_http.last_url);
    const int asked = g_http.requests;
    update(&set);
    CHECK(g_http.requests == asked + 1, "once: the next fetch is the METAR alone (%d)", g_http.requests - asked);
    s_rwy_for[0] = '\0';
    g_http.status = 500;
    update(&set);
    CHECK(!s_rwy_for[0], "a failure leaves them to come with the next");
    return fake_done();
}
