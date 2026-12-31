[← Overhead](../README.md)

# Clock, dimming, alerts and statistics

The clock and night dimming, the screen off overnight or at weekends, the overhead,
emergency and watchlist alerts and the chime, and the statistics and
overhead log on the configuration page.

## Clock and dimming

The timezone is a POSIX TZ string, because that is what the C library
(picolibc) understands.
The page lists common zones, suggests the browser's own when none is saved,
and takes any other rule typed in (`GMT0BST,M3.5.0/1,M10.5.0`). Night
dimming either follows the sun's elevation at the radar centre (below
-0.833°, which is sunset and sunrise with refraction) or local clock times.
Moving a brightness slider on the page shows that level for 8 seconds without
saving. While an overhead, emergency or watchlist alert is active, a dimmed
screen comes back to the daytime brightness (the setting, which may be under
100%). Each aircraft chimes once and again only after it has been
out of the alert for two minutes; overhead, emergency and watchlist alerts
keep separate lists, so one doesn't silence another.

## The watchlist

The watchlist (`main/core/watch.c`) matches each entry against an
aircraft's type, registration (with or without its dash), callsign and
address, in any case; a trailing `*` matches the start. It can also take
every military aircraft, and any type first seen here today: the statistics
keep every type ever seen, with the days it was seen on, and a type only
counts as new once that list is three days old, so a new device doesn't
alert for everything. A watched aircraft shows whatever the display filter
says, as an emergency does; its banner comes after an emergency's and an
overhead alert's, since it can stay in range for many minutes.

## Screen off overnight or at weekends

With "Screen off overnight", the backlight goes off between the set times
once nobody has touched the screen for two minutes (LVGL's own idle time).
"Screen off all weekend" does the same all Saturday and Sunday, by local
time. With both, the overnight switch is called "Screen off weekday nights",
since the weekend nights are off anyway: the screen is off from Friday
night until Monday morning.
While it is off, a transparent layer over everything takes the waking touch,
so it can't also select an aircraft or step the range. Alerts neither wake
it nor chime meanwhile. The configuration page's sliders still preview.

"In those hours" can show a split-flap clock instead (`main/ui/clock_ui.c`):
the time, turning only the digits that change, the date, and the nearest
station's weather with the runway in use, when the weather is on and there is
a report. It is local time, or UTC if the radar's clock is UTC only. The
backlight stays on, at the night level while dimmed. Everything else is as
with the screen off: two minutes untouched, a touch brings the radar back,
and no alerts. It is an LVGL screen of its own, so the radar isn't drawn
under it, and its digits are filled from outlines once, the first time, into
about 2 MB of PSRAM.

![The split-flap clock on the Tab5](images/clock.png)

## Statistics

<img src="images/page-today.png" width="420" alt="The configuration page's status and the day's statistics: counts by hour, top airlines and types, and the aircraft that came overhead">

The day's counts (`main/core/stats.c`) take each aircraft once by ICAO address,
in a table in PSRAM, if it comes within the radar's range; an hour's bar is
the aircraft seen in that hour. Altitudes over 60,000 ft and speeds over
750 kt are taken as glitches. An airline's count is its aircraft, by the
three letters their callsigns start with, once each when the callsign first
shows; airlines that fly as two codes (BAW and SHT) are added together on
the page. At local midnight the day goes into a history of the last 30, from
which the page shows the average of the last week's whole days (counted from
midnight to midnight, so a day the device was off for part of doesn't pull
it down), the most in a day and the running total. Every 10 minutes while
they change, at least hourly, and as the device restarts, the counts and the
history are saved to a `stats` partition, so a restart or an update carries
on with the day; a day that ended while the device was off is added to the
history at the next start. A device that has only ever been updated over
WiFi has no such partition and starts again at each restart.

Each save goes in the sectors just after the one before, going round the
partition and back to its start, which spreads the wear, and can be any
size up to a third of it (about 85 KB; the biggest is about 42 KB), so the
next save never erases the newest. A save is written header last: one cut
off part way has no header, the one before it loads, and the next save goes
in the same place. At start-up every sector is looked at for a save, and the
newest whole one loads. Up to save version 3 the saves were in eight 32 KB
slots in turn; those start on sectors too, so they still load.

Types are counted the same way, once each, by their ICAO designator, with
GND, TWR and SERV (airport vehicles and towers) left out. A book keeps every
type ever seen here (1,024 at most) with the number of days it was seen on
and the first and last of them, as local dates. The rarest are today's types
seen here on the fewest days, then the fewest today, so a type seen once a
day for a week is commoner than one seen fifty times today alone; until the
book has a week or two behind it, most types are on one day and the list is
just the fewest today. A type is new when its first day is today, once the
book is three days old: before that, everything would be. Each of today's
types (up to 256 a day) also keeps its latest aircraft: the one that came
most lately, its registration (up to 8 characters) filled in when the feed
sends it, or else its address. It moves to another of the type only once it
has gone, so with several in range it doesn't flicker; one that comes back
after another has gone is the latest again. The page shows it with the
rarest, with how many more there were, linked to its track on
[adsb.fi](https://globe.adsb.fi)'s
map. The whole book downloads as a CSV (`/api/types.csv`), rarest first
(the fewest days, then the most lately seen): each type's name, the days it
was seen on, the first and last, today's count and today's latest aircraft.
These were added to the saves in v1.0.11 (version 3; 128 types a day and
320 in the book at most) and the latest aircraft in version 4. A version 3
save loads without them, converted where it was read, so nothing is lost
if memory is short; a version 2 save loads without the types at all.

## The overhead log

The overhead list (`main/core/passes.c`) uses the overhead alert's distance
and ceiling, whether the alert is on or not. Each pass is written to flash
as it ends, a 32-byte record (CRC-16 checked; registrations up to 8
characters) in a ring of 4 KB sectors, the oldest sector erased as the ring
comes round to it. Those overhead as the device restarts, or before the
low-battery power-off, are written then (as the statistics are saved). At
boot the newest record says where it got to. Reading it back looks at every
slot and sorts by time, because a pass is logged as it ends but timed at
its closest, and a power cut can leave a gap; a write that fails leaves its
slot behind and the pass waits, to be written with the next or within a
minute. It has a `passes` partition of its
own (512 KB, 16,384 passes), added in v1.0.11 after `stats` without moving
anything, so only on devices flashed over USB or from the web flasher since.
A device updated over WiFi keeps it in the end of `aipcache` instead
(384 KB, 12,288 passes), which the OpenAIP map, at most 640 KB, leaves
free; without either, today's are in RAM alone. The page shows today's, the
last 7 or 30 days' or all of them (the newest 3,000), and
`/api/passes.csv` downloads every one, oldest first, then those overhead
now as far as they have got (a pass ends a minute after the aircraft leaves
the circle, and is only logged then).

## The chime

The chime is the Tab5's ES8388 and speaker, or
the 3.4C's ES8311 and a speaker on its header, opened for each chime so the
amplifier is off between them.
