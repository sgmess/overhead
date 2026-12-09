# esp_driver_ppa, patched

ESP-IDF 6.1.1's PPA driver (`components/esp_driver_ppa`, copied without its
`test_apps`), with one change in `src/ppa_srm.c`: the scale-rotate-mirror
engine always bypasses macro-block ordering
(`ppa_ll_srm_bypass_mb_order(..., true)`), instead of only when IDF's
DIG-734 workaround reckons it necessary. That was the change
`esp_lvgl_adapter` shipped as `0001-bugfix-ppa-Temporary-fix-for-the-PPA-hang-issue.patch`
for IDF 6.0, applied here by hand to 6.1.0 in October 2026.

IDF 6.1.1 corrected its condition for 90° and 270° rotations (the adapter's
patch is now that correction, and its README says 6.1.1 needs none), but on
the Tab5 that still isn't enough: with the sweep drawn in 2 line segments,
6.1.1's own driver froze within seconds of every boot, as 6.1.0's did
(9 Dec 2026). So the copy was redone from 6.1.1 with the same change.

Why: in landscape the Tab5 draws through esp_lvgl_adapter in
`TRIPLE_PARTIAL` mode, and the PPA rotates every flushed area. With IDF's
condition, a rotation sometimes never finished: the LVGL task waited in
`ppa_do_operation()` forever, holding the display lock, and the screen froze
(backtrace over JTAG, 19 Oct 2026; docs/PERFORMANCE.md). Small or irregular
areas made it likely: the sweep drawn in fewer, larger pieces froze within
seconds.

Being in `boards/tab5/`, a component directory of the Tab5 build only, it
replaces IDF's own component for that board. The 3.4C doesn't rotate.
Its `CMakeLists.txt` stops the build on any IDF but 6.1.1. On a new IDF,
check whether its own driver still hangs: build the Tab5 without this
directory and with `SWEEP_SEGS` 2 (`main/ui/radar_priv.h`), turn the sweep
on in landscape, and watch `display_restarts` in `/api/state` (it counts
since power-on). Both 6.1.0's and 6.1.1's froze within seconds. If it no
longer does over half an hour, delete this directory; if it does, copy the
new driver here and make the same change again, and run the same test.
