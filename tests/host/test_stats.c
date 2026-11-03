// main/core/stats.c on the PC: the type book across a clock change, the
// counts saved and loaded again, from this format and the two before, the
// saves going round the partition, and each type's latest aircraft.

#include "fake.h"
#define time(x) fake_time(x)
#define CONFIG_SPIRAM_XIP_FROM_PSRAM 1 // so it saves to flash
#include "stats.c"

#include <stdlib.h>

#define PART PART_SIZE

// As at boot: the module's state gone, the flash as it was
static void reboot(void)
{
    s_lock = NULL;
    s_day = -1;
    s_next = 0;
    s_seq = 0;
    s_last_hour = -1;
    s_dirty = false;
    s_saved_us = 0;
    memset(&s_today, 0, sizeof(s_today));
    memset(&s_history, 0, sizeof(s_history));
}

// Local time, as the device's clock would be
static time_t local(int y, int mo, int d, int h)
{
    struct tm tm = {.tm_year = y - 1900, .tm_mon = mo - 1, .tm_mday = d, .tm_hour = h, .tm_isdst = -1};
    return mktime(&tm);
}

static void see_reg(const char *hex, const char *type, const char *reg)
{
    aircraft_t a = {.lat = 51.5, .lon = -0.1, .alt_ft = 30000, .gs_kt = 400};
    strcpy(a.hex, hex);
    strcpy(a.type, type);
    strcpy(a.reg, reg);
    strcpy(a.callsign, "TST1");
    stats_update(&a, 1, 51.5, -0.1, 25);
}

static void see(const char *hex, const char *type)
{
    see_reg(hex, type, "");
}

// The newest whole save in flash, as load() would find it; -1 for none
static long newest(const uint8_t *flash)
{
    long best = -1;
    uint32_t best_seq = 0;
    for (size_t at = 0; at + sizeof(save_hdr_t) <= PART; at += SECTOR) {
        const save_hdr_t *h = (const save_hdr_t *)(flash + at);
        if (!header_ok(&g_parts[0], at, h)) continue;
        if (save_crc(h, (const uint32_t *)(flash + at + sizeof(*h)), flash + at + sizeof(*h) + h->n * 4) != h->crc) continue;
        if (best < 0 || h->seq > best_seq) {
            best = (long)at;
            best_seq = h->seq;
        }
    }
    return best;
}

// Today's type in st, or NULL
static const stats_type_t *find_type(const stats_t *st, const char *type)
{
    for (int k = 0; k < STATS_TOP_TYPES && st->types[k].count; k++) {
        if (!strcmp(st->types[k].type, type)) return &st->types[k];
    }
    return NULL;
}

int main(void)
{
    uint8_t *flash = malloc(PART);
    memset(flash, 0xff, PART);
    g_parts[0] = (esp_partition_t){.label = "stats", .size = PART, .mem = flash};

    printf("New Zealand's clocks going forward\n");
    setenv("TZ", "NZST-12NZDT,M9.5.0,M4.1.0/3", 1);
    tzset();
    // The book begins a week before; the clocks go forward on Sunday 27 Sep 2026
    g_now = local(2026, 9, 20, 12);
    reboot();
    see("400001", "A320");
    g_now = local(2026, 9, 27, 10);
    see("400002", "B748");
    CHECK(stats_new_type("B748"), "a type first seen on the 27th is new that day");
    g_now = local(2026, 9, 28, 10);
    see("400003", "A320");
    CHECK(!stats_new_type("B748"), "and not on the 28th, the next date, across the change");
    struct tm a = {.tm_year = 126, .tm_mon = 8, .tm_mday = 27}, b = a;
    b.tm_mday = 28;
    CHECK(day_no(&b) == day_no(&a) + 1, "consecutive dates, consecutive numbers (%u, %u)", day_no(&a), day_no(&b));
    stats_t st;
    stats_get(&st);
    char date[16] = "";
    struct tm first;
    for (int k = 0; k < STATS_RARE_TYPES && st.rare[k].days; k++) {
        if (strcmp(st.rare[k].type, "A320")) continue;
        localtime_r(&st.rare[k].first, &first);
        strftime(date, sizeof(date), "%d %b", &first);
    }
    CHECK(strcmp(date, "20 Sep") == 0, "the A320's first day shown as the right date: %s", date);

    printf("Saved and loaded\n");
    setenv("TZ", "GMT0BST,M3.5.0/1,M10.5.0", 1);
    tzset();
    memset(flash, 0xff, PART);
    g_now = local(2026, 10, 23, 9);
    reboot();
    see("400011", "A388");
    see("400012", "A388");
    see("400013", "B788");
    save();
    reboot();
    g_now += 60;
    see("400013", "B788"); // the first count after the restart loads the save
    stats_get(&st);
    CHECK(st.seen == 3, "today's aircraft back: %d", st.seen);
    CHECK(st.types_today == 2 && !strcmp(st.types[0].type, "A388") && st.types[0].count == 2,
          "today's types back: %d, %s x%d", st.types_today, st.types[0].type, st.types[0].count);
    CHECK(st.types_known == 2, "the book back: %d", st.types_known);

    printf("The latest of each type\n");
    see_reg("400014", "B788", "G-ZBKA");
    see_reg("400015", "B788", "G-ZBKB");
    see("400016", "C172"); // no registration from the feed
    stats_get(&st);
    const stats_type_t *b788 = find_type(&st, "B788"), *c172 = find_type(&st, "C172");
    CHECK(b788 && b788->count == 3 && !strcmp(b788->reg, "G-ZBKB") && !strcmp(b788->hex, "400015"),
          "the B788's latest: %s %s", b788 ? b788->reg : "-", b788 ? b788->hex : "-");
    CHECK(c172 && !c172->reg[0] && !strcmp(c172->hex, "400016"), "one without a registration has its address");
    see_reg("400017", "A124", "UR-82008");
    stats_get(&st);
    bool rare_reg = false;
    for (int k = 0; k < STATS_RARE_TYPES && st.rare[k].days; k++) {
        if (!strcmp(st.rare[k].type, "A124")) rare_reg = !strcmp(st.rare[k].reg, "UR-82008");
    }
    CHECK(rare_reg, "and the rarest have it too");
    save();
    reboot();
    g_now += 60;
    see("400011", "A388"); // not a B788: one in range would be its latest
    stats_get(&st);
    b788 = find_type(&st, "B788");
    CHECK(b788 && !strcmp(b788->reg, "G-ZBKB") && b788->count == 3, "kept through a restart: %s", b788 ? b788->reg : "-");

    printf("The latest as they come and go (the fifth review)\n");
    aircraft_t two[2] = {{.lat = 51.5, .lon = -0.1, .alt_ft = 30000, .gs_kt = 400},
                         {.lat = 51.5, .lon = -0.1, .alt_ft = 30000, .gs_kt = 400}};
    strcpy(two[0].hex, "400021");
    strcpy(two[0].type, "B744");
    strcpy(two[1].hex, "400022");
    strcpy(two[1].type, "B744");
    strcpy(two[1].reg, "G-CIVB");
    stats_update(&two[0], 1, 51.5, -0.1, 25); // A, its registration not yet sent
    stats_get(&st);
    const stats_type_t *b744 = find_type(&st, "B744");
    CHECK(b744 && !b744->reg[0] && !strcmp(b744->hex, "400021"), "A, without a registration yet");
    strcpy(two[0].reg, "G-CIVA");
    stats_update(&two[0], 1, 51.5, -0.1, 25);
    stats_get(&st);
    b744 = find_type(&st, "B744");
    CHECK(b744 && !strcmp(b744->reg, "G-CIVA"), "its registration, a poll later: %s", b744 ? b744->reg : "-");
    stats_update(two, 2, 51.5, -0.1, 25); // B arrives with A still here
    stats_get(&st);
    b744 = find_type(&st, "B744");
    CHECK(b744 && !strcmp(b744->reg, "G-CIVB"), "B, the newer: %s", b744 ? b744->reg : "-");
    stats_update(two, 2, 51.5, -0.1, 25);
    stats_get(&st);
    b744 = find_type(&st, "B744");
    CHECK(b744 && !strcmp(b744->reg, "G-CIVB"), "both still here: B stays, no flicker: %s", b744 ? b744->reg : "-");
    stats_update(&two[0], 1, 51.5, -0.1, 25); // B gone, A still here
    stats_get(&st);
    b744 = find_type(&st, "B744");
    CHECK(b744 && !strcmp(b744->reg, "G-CIVA") && b744->count == 2,
          "B gone: A, seen since, is the latest: %s x%d", b744 ? b744->reg : "-", b744 ? b744->count : 0);
    stats_update(&two[1], 1, 51.5, -0.1, 25); // and back again
    stats_get(&st);
    b744 = find_type(&st, "B744");
    CHECK(b744 && !strcmp(b744->reg, "G-CIVB"), "B back: B: %s", b744 ? b744->reg : "-");
    save();

    printf("A version 3 save\n");
    // The newest save, rewritten as version 3 at an old slot's place
    long at3 = newest(flash);
    CHECK(at3 >= 0, "a save to start from");
    save_hdr_t h;
    memcpy(&h, flash + at3, sizeof(h));
    uint32_t *packed = malloc(h.n * 4);
    memcpy(packed, flash + at3 + sizeof(h), h.n * 4);
    types_v3_t v3 = {.book_since = s_types->book_since};
    for (int k = 0; k < TYPE_SLOTS_V3; k++) {
        memcpy(v3.today[k].type, s_types->today[k].type, 4);
        v3.today[k].count = s_types->today[k].count;
    }
    memcpy(v3.book, s_types->book, sizeof(v3.book));
    h.version = 3;
    h.seq = s_seq + 1;
    h.crc = save_crc(&h, packed, &v3);
    const size_t slot5 = 5 * 32 * 1024;
    memset(flash + slot5, 0xff, 32 * 1024);
    memcpy(flash + slot5, &h, sizeof(h));
    memcpy(flash + slot5 + sizeof(h), packed, h.n * 4);
    memcpy(flash + slot5 + sizeof(h) + h.n * 4, &v3, sizeof(v3));
    memset(s_types, 0, sizeof(*s_types));
    reboot();
    g_now += 60;
    see("400013", "B788");
    stats_get(&st);
    b788 = find_type(&st, "B788");
    CHECK(st.seen == 9 && b788 && b788->count == 3 && b788->days == 1,
          "it loads, the types without their latest: %d aircraft, B788 x%d on %d days",
          st.seen, b788 ? b788->count : 0, b788 ? b788->days : 0);
    CHECK(st.types_known == 5, "the book back: %d", st.types_known);
    // The first count after loading saved already
    CHECK(newest(flash) == (long)(slot5 + SPAN(save_size(&h))), "the next save goes after it: %ld", newest(flash));

    // A save from before types (version 2): the counts load, without them
    const size_t at = (size_t)newest(flash);
    memcpy(&h, flash + at, sizeof(h));
    h.version = 2;
    h.crc = save_crc(&h, (const uint32_t *)(flash + at + sizeof(h)), NULL);
    memcpy(flash + at, &h, sizeof(h));
    memset(s_types, 0, sizeof(*s_types));
    reboot();
    g_now += 60;
    see("400013", "B788");
    stats_get(&st);
    CHECK(st.seen == 9, "a version 2 save still loads: %d aircraft", st.seen);

    printf("Round the partition\n");
    memset(flash, 0xff, PART);
    g_now = local(2026, 10, 24, 9);
    memset(s_types, 0, sizeof(*s_types));
    reboot();
    int seen = 0, wraps = 0;
    size_t last = 0;
    bool kept = true;
    for (int round = 0; round < 60; round++) {
        // More each time, so the saves grow, to as big as they get
        for (int k = 0; k < 120 && seen < TABLE_FULL; k++) {
            char hex[8];
            snprintf(hex, sizeof(hex), "%06x", 0x500000 + seen++);
            see(hex, "A320");
        }
        save();
        if (s_next < last) wraps++;
        last = s_next;
        reboot();
        g_now += 1;
        see("500000", "A320");
        stats_get(&st);
        if (st.seen != seen) kept = false;
    }
    CHECK(kept && seen == TABLE_FULL, "every save loads back as it went round: %d aircraft", seen);
    CHECK(wraps >= 3, "round the partition %d times", wraps);

    printf("A save cut off\n");
    see("5ffff0", "A320"); // past TABLE_FULL: not counted
    s_dirty = true;
    const long before = newest(flash);
    g_flash_fail_writes = 1;
    save();
    CHECK(s_dirty && newest(flash) == before, "still to save, the save before it still the newest");
    reboot();
    g_now += 1;
    see("500000", "A320");
    stats_get(&st);
    CHECK(st.seen == TABLE_FULL, "and it loads: %d aircraft", st.seen);

    printf("A book past the old size\n");
    memset(flash, 0xff, PART);
    memset(s_types, 0, sizeof(*s_types));
    g_now = local(2026, 10, 25, 9);
    reboot();
    int hexes = 0;
    for (int day = 0; day < 4; day++) {
        g_now = local(2026, 10, 25 + day, 9);
        for (int k = 0; k < (day == 3 ? 200 : 100); k++) {
            char hex[8], type[6];
            snprintf(hex, sizeof(hex), "%06x", 0x600000 + hexes++);
            snprintf(type, sizeof(type), "T%03d", day == 3 ? 200 + k : day * 100 + k);
            see(hex, type);
        }
    }
    stats_get(&st);
    CHECK(st.types_today == 200, "200 types in a day: %d", st.types_today);
    CHECK(st.types_known == 400, "400 types in the book: %d", st.types_known);
    CHECK(stats_new_type("T399") && !stats_new_type("T000"), "new types today found by their book entries");
    see_reg("6fffff", "T399", "N399T"); // T399's latest
    stats_book_t *book = malloc(STATS_BOOK_MAX * sizeof(*book));
    const int nb = stats_book(book, STATS_BOOK_MAX);
    // Seen on one day, the latest first: T300-T399 (the 28th), T100-T199
    // (the 26th), T000-T099 (the 25th); then T200-T299, on two
    CHECK(nb == 400 && book[0].days == 1 && book[0].today && !strcmp(book[0].type, "T300") &&
              book[299].days == 1 && !strcmp(book[299].type, "T099") && book[300].days == 2 &&
              !strcmp(book[300].type, "T200") && book[300].today == 1,
          "the book, rarest first: %d, %s %s %s", nb, book[0].type, book[299].type, book[300].type);
    const stats_book_t *t399 = NULL;
    for (int k = 0; k < nb; k++) {
        if (!strcmp(book[k].type, "T399")) t399 = &book[k];
    }
    CHECK(t399 && t399->today == 2 && !strcmp(t399->reg, "N399T") && !strcmp(t399->hex, "6fffff"),
          "with today's count and latest: %d %s", t399 ? t399->today : -1, t399 ? t399->reg : "-");
    struct tm d;
    localtime_r(&book[299].first, &d);
    CHECK(d.tm_mday == 25 && book[299].last == book[299].first, "and its dates: the %d", d.tm_mday);
    CHECK(stats_book(book, 10) == 10, "no more than asked for");
    free(book);
    save();
    reboot();
    g_now += 60;
    see("600000", "T300");
    stats_get(&st);
    CHECK(st.types_known == 400 && stats_new_type("T399"), "and kept: %d", st.types_known);
    return fake_done();
}
