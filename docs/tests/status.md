# Test: status reports and link health

Covers demo step 4a (`docs/demo_plan.md`, Order): the OTM's feed and supercap readings and its status
reports (system_plan items 12, 13, 16), and the ICM marking a lamp offline after 1 s without being
heard (item 15), with `STATUS` events and the `STATUS ON` stream for the app.

Code: `src/otm_status.c` (OTM), `src/cab_wireless.c` (ICM, `check_lamps`)
Tests: `test/test_otm_status` (OTM), `test/test_cab_wireless` (ICM)

## Equipment

- 2 ESP32-S3 dev modules (paired, see `docs/tests/pairing.md`), or the PCBs
- Bench power supply 0–30 V, multimeter
- For the OTM feeds on the breadboard: two 10 kΩ / 1.5 kΩ dividers into GPIO4 and GPIO5, and the
  supercap circuit with its 100 kΩ / 100 kΩ sense into GPIO7 (`docs/tests/board_bringup.md`)

## 1. Automated tests

```
pio test -e icm_test -f test_cab_wireless
pio test -e otm_test -f test_otm_status
```

`test_otm_status` jumpers: GPIO11 → GPIO4 (feed A), GPIO12 → GPIO5 (feed B), GPIO13 → GPIO7 (cap).

- [ ] `test_cab_wireless` passes, including: a `STATUS` event when a lamp first appears, when its feeds
      change and when it goes offline / online; nothing when nothing changed; `STATUS ON` sends one
      line per lamp per second; one lost packet doesn't mark a lamp offline.
- [ ] `test_otm_status` passes: divider math and the 9 V / 6 V thresholds; a report every 1 s; a report
      within 60 ms of a feed changing; with both feeds gone, a report every 20 ms while no ICM
      acknowledges.

## 2. Two boards with the app

Pair the OTM, connect the app, open the lamp's details on Home.

### Feeds (bench supply on the feed dividers)

- [ ] Both feeds at 12 V: the lamp shows both feeds present (`AB`), no "needs attention".
- [ ] Lower feed B slowly: it reads missing below about 6 V, not before. Raise it: present again above
      about 9 V. Record the switch points: off ____ V, on ____ V.
- [ ] With feed B off, the app shows "12 V feed B missing" within about 1 s.
- [ ] Supercap voltage in the status (debug screen, `STATUS`) matches the multimeter within 5 %.

### Power lost (both feeds removed)

- [ ] Remove both feeds at once: the OTM log shows `Power lost: reported to the ICM` within 100 ms,
      and the ICM's `STATUS` for it shows feeds `-`.
- [ ] The OTM keeps running on the supercap for ____ s (expected 10–20 s), then goes offline in the app.
- [ ] Power back: the lamp is back online with feeds `AB` within 2 s.

### Link health

- [ ] Unplug the OTM's USB (no supercap on the dev module): the app shows the lamp disconnected within
      about 1.5 s.
- [ ] Plug it back in: online again within 2 s of it booting.
- [ ] Move the OTM away (or shield it) until packets start dropping: the lamp stays online as long as
      some packets get through each second (it must not flicker on single lost packets).
- [ ] App diagnostics screen open (`STATUS ON`): one status line per lamp every second; closing it or
      disconnecting stops them.

## Results

| Date | Boards | Tester | Part 1 | Part 2 | Feed switch points (off / on) | Hold-up time | Notes |
|---|---|---|---|---|---|---|---|
| | | | | | | | |
