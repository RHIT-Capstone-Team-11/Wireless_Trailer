# Beta tuning: values to measure and set

Values in the code and plan that were **chosen without a measurement**: guesses, rules of thumb, or
"tune in testing". Each one gets tested once a beta system is running (ICM + OTMs on a truck and
trailer), and its value is then set from the result, with the reason written here.

Run these together on the beta rather than one at a time on the bench: most depend on the whole
system running (radio traffic, BLE, all lamps).

How to use:

- Each item lists the current value, where it lives, why it's a guess, how to test it, and what the
  result decides.
- When an item is done, fill in **Result**, change the value in the code if needed, and replace the
  "guess" comment next to it in the code with a pointer to this file.
- Values the plan marks "not chosen yet" are included, so nothing gets picked on the spot later.

Groups:

- [A. ICM vehicle inputs](#a-icm-vehicle-inputs) (T1–T6)
- [B. ESP-NOW link](#b-esp-now-link) (T7–T13)
- [C. Power loss and startup](#c-power-loss-and-startup) (T14–T16)
- [D. OTM lamp faults](#d-otm-lamp-faults) (T17)
- [E. BLE and app](#e-ble-and-app) (T18–T22)
- [G. Security](#g-security) (T23)
- [F. Decided by feel: check with a driver](#f-decided-by-feel-check-with-a-driver)
- [Not on this list](#not-on-this-list-already-have-a-source)

**Missing requirement:** there is no end-to-end delay target (truck signal → trailer lamp) in
`problem_definition.md`. T2, T7 and T8 need one to pass or fail against. Agree it with the client
before testing.

---

## A. ICM vehicle inputs

### T1. On/off thresholds: 7 V on, 3 V off

- **Where:** `include/board_config.h` (`VEHICLE_INPUT_ON_THRESHOLD_MV`, `_OFF_THRESHOLD_MV`)
- **Why it's a guess:** common practice for 12 V lamp signals; not measured on this truck.
- **Test:** with the interposer and ICM on the truck, measure each tapped output (left, right,
  running) with the lamp function **on** and **off**: engine off, engine running, and while cranking.
  Note the lowest "on" voltage and highest "off" voltage seen, including check pulses.
- **Decides:** ON threshold sits clearly below the lowest "on" voltage; OFF threshold clearly above
  the highest "off" voltage. Record the measured levels and the margin chosen.
- **Result:**

### T2. Input sample period: 5 ms

- **Where:** `include/board_config.h` (`VEHICLE_INPUT_SAMPLE_PERIOD_MS`)
- **Why it's a guess:** "common automotive scan rate"; not derived from a delay target.
- **Test:** scope a truck lamp output and the matching trailer lamp together; measure the delay from
  truck signal to trailer lamp over many toggles (turn signal and brake). Also needed by T3: the
  period must be short enough to measure the shortest check pulse.
- **Decides:** keep 5 ms if the end-to-end delay meets the agreed target (see "Missing requirement")
  and T3 works; otherwise change it.
- **Result:**

### T3. Check-pulse filter time (not chosen yet)

- **Where:** not in code yet. [system_plan.md item 18](../system_plan.md#18-turn-signal-flashing-and-check-pulses)
- **Test:** scope each trailer-module lamp output (C2498C pins 1, 8, 12) with the interposer and ICM
  connected and no trailer lamps; measure check-pulse width and repeat rate.
- **Decides:** the filter time (ignore on-pulses shorter than it), longer than the longest check pulse
  and shorter than the shortest real signal.
- **Result:**

### T4. Sampling task stack: 4096 bytes

- **Where:** `src/vehicle_inputs.c` (`SAMPLE_TASK_STACK_BYTES`)
- **Why it's a guess:** sized for logging plus an unknown change callback; not measured.
- **Test:** add `-DVEHICLE_INPUTS_STACK_REPORT` to `[env:icm]` build flags. The log then shows
  `Stack: at most N of 4096 bytes used` each time use reaches a new high. Run with the **real**
  callback connected (light packet sent over ESP-NOW), every input toggling, and BLE connected. Take
  the highest N.
- **Decides:** `SAMPLE_TASK_STACK_BYTES` = highest N plus a margin (agree the margin rule before
  testing). Then remove the report code and flag.
- **Result:**

### T5. Sampling task priority: 10

- **Where:** `src/vehicle_inputs.c` (`SAMPLE_TASK_PRIORITY`)
- **Why it's a guess:** chosen to sit above normal app tasks and below Wi-Fi; not checked under load.
- **Test:** under full load (BLE connected with `STATUS ON`, a log download running, ESP-NOW sending,
  all inputs toggling), log the time between samples for a few minutes.
- **Decides:** keep it if no samples are late or skipped; otherwise raise it (staying below Wi-Fi).
- **Result:**

### T6. Load resistors on tapped outputs (only if needed)

- **Where:** interposer hardware. [system_plan.md item 18](../system_plan.md#18-turn-signal-flashing-and-check-pulses)
- **Test:** with the interposer and ICM connected, turn on each lamp function; check the dash for
  trailer lamp warnings and scan for trailer-module trouble codes.
- **Decides:** whether load resistors are needed, and their value from the trailer module's detection
  threshold (found by testing).
- **Result:**

---

## B. ESP-NOW link

### T7. Light packet repeat: every 50 ms

- **Where:** [system_plan.md item 10](../system_plan.md#10-startup-and-reconnect),
  `problem_definition.md` (not in code yet)
- **Why it's a guess:** the rate used in early testing, not checked with 16 lamps, BLE active and
  status traffic.
- **Test:** with all lamps paired, BLE connected and status reports running, measure light-packet
  loss per lamp at the trailer's farthest lamp, parked and driving.
- **Decides:** the repeat rate, with T8 (link-lost time is a number of missed packets).
- **Result:**

### T8. Link lost after ~150 ms (3 missed packets)

- **Where:** [system_plan.md item 11](../system_plan.md#11-link-lost) (not in code yet)
- **Why it's a guess:** "3 missed packets" was not based on measured loss.
- **Test:** drive and park in real conditions (yard, highway, near other trucks and Wi-Fi) for
  several hours; count false link-lost events. Also unplug the ICM and measure time to detection.
- **Decides:** the number of missed packets before "lost": no false alarms during the test, still
  fast enough to warn the driver.
- **Result:**

### T9. Peer timeout / lamp silent: ~3 s

- **Where:** `src/cab_wireless.c` (`CAB_PEER_TIMEOUT_TICKS`), `src/trailer_wireless.c`
  (`TRAILER_PEER_TIMEOUT_TICKS`), [system_plan.md item 15](../system_plan.md#15-paired-otm-not-responding)
  (`LAMP_SILENT` INFO stage)
- **Why it's a guess:** about 3 missed 1 s status reports; not based on measured loss.
- **Test:** same runs as T8; count `LAMP_SILENT` INFO alerts on lamps that were actually working.
- **Decides:** the timeout, with no false alerts during the test.
- **Result:**

### T10. Lamp silent "persists" time before WARNING (not chosen yet)

- **Where:** [system_plan.md item 15](../system_plan.md#15-paired-otm-not-responding) ("tune in testing")
- **Test:** same runs as T8; record how long real silences last (e.g. a lamp briefly shadowed) versus
  a lamp that is truly off.
- **Decides:** how long INFO lasts before it becomes a WARNING (beep + phone).
- **Result:**

### T11. OTM status report: every 1 s

- **Where:** [system_plan.md item 16](../system_plan.md#16-otm-status-reports) (not in code yet)
- **Why it's a guess:** "about once a second" was not checked against radio load.
- **Test:** as T7: with 16 lamps reporting, check light-packet loss doesn't rise compared with status
  reports off.
- **Decides:** the status rate (it also sets T9).
- **Result:**

### T12. ESP-NOW channel: 1

- **Where:** `include/cab_wireless.h`, `include/trailer_wireless.h`
  (`*_WIRELESS_WIFI_CHANNEL`)
- **Why it's a guess:** a fixed default; not checked against Wi-Fi at the client's sites.
- **Test:** during T8, also run at the client's yard; scan which Wi-Fi channels are busy there and
  compare packet loss on channel 1 with a quiet channel.
- **Decides:** keep channel 1 or pick another.
- **Result:**

### T13. Pairing broadcast period and `LOST` after ~5 s

- **Where:** `src/trailer_wireless.c` (`PAIR_BROADCAST_PERIOD_US`, not defined yet),
  [app_protocol.md](../app_protocol.md) (`LOST` after about 5 s)
- **Why it's a guess:** no broadcast period has been chosen; 5 s was chosen without one.
- **Test:** with 16 unpaired lamps powered, start pairing; check every lamp shows up in the app, and
  no lamp flickers between `FOUND` and `LOST`.
- **Decides:** the broadcast period, and the `LOST` time as a number of missed broadcasts.
- **Result:**

---

## C. Power loss and startup

### T14. `POWER_LOST` resend gap and supercap coverage

- **Where:** [system_plan.md item 12](../system_plan.md#12-trailer-unplugged) ("every few
  milliseconds"; not in code yet)
- **Test:** unplug the trailer many times; measure how long each OTM runs on its supercap and how many
  resends it gets out, with and without the ICM's acknowledgment.
- **Decides:** the gap between resends, so the supercap still covers enough resends to get through.
- **Result:**

### T15. `UNPLUGGED` grouping window: ~2 s

- **Where:** [system_plan.md item 12](../system_plan.md#12-trailer-unplugged),
  [app_protocol.md](../app_protocol.md) section 8 ("firmware-tunable")
- **Test:** unplug the trailer many times; record the spread between the first and last `POWER_LOST`
  received from all lamps.
- **Decides:** the window: longer than the largest spread seen, so one unplug never shows as several
  `LAMP_POWER_LOST` alerts.
- **Result:**

### T16. `LAMPS_MISSING` checked 10 s after power-up

- **Where:** [system_plan.md item 15](../system_plan.md#15-paired-otm-not-responding),
  [app_protocol.md](../app_protocol.md) section 8
- **Why it's a guess:** OTM boot and connect time hasn't been measured.
- **Test:** power-cycle the truck many times (including cold mornings); measure time from power-up to
  the last lamp checking in.
- **Decides:** keep 10 s if it's clearly longer than the slowest check-in; otherwise lengthen it.
- **Result:**

---

## D. OTM lamp faults

### T17. Lamp fault thresholds (not chosen yet)

- **Where:** not in code yet. [system_plan.md item 14](../system_plan.md#14-lamp-fault); lamp driver
  current-sense pin in `include/board_config.h`
- **Test:** on each output, read the lamp driver's current sense with a good lamp, no lamp (open),
  and a shorted output, for every lamp type the client uses.
- **Decides:** current-sense limits for "open" and "short", and how long a fault must last before it
  is reported.
- **Result:**

---

## E. BLE and app

### T18. BLE advertising interval (not chosen yet)

- **Where:** [app_protocol.md](../app_protocol.md) section 2 ("firmware tuning choice")
- **Test:** with several phones (iPhone and Android), measure time to find the ICM; at the same time
  measure light-packet loss (T7), since BLE shares the radio with ESP-NOW.
- **Decides:** the slowest interval that is still found well within the app's 10 s scan, without
  hurting ESP-NOW.
- **Result:**

### T19. App reply timeouts: 5 s / 10 s / 15 s

- **Where:** [app_protocol.md](../app_protocol.md) sections 5–6
- **Why it's a guess:** set before the ICM firmware existed.
- **Test:** time the ICM's actual reply to each command, especially `LABEL` and `REMOVE` (both reach a
  lamp over ESP-NOW), including when that lamp is far away or off.
- **Decides:** each timeout: clearly longer than the slowest real reply. Tell the app team if any
  change (the protocol doc is the source of truth).
- **Result:**

### T20. Log size: status record every 10 s, "about a week" of history

- **Where:** [system_plan.md](../system_plan.md) (history log), [app_protocol.md](../app_protocol.md)
  section 9
- **Why it's a guess:** history length was estimated, not measured.
- **Test:** run a full day; check the flash used per day and the download time for a full log.
- **Decides:** keep 10 s, or change it (or the log size) to get the history length wanted.
- **Result:**

### T21. Firmware update: transfer times and 3 retries

- **Where:** [system_plan.md](../system_plan.md) (firmware updates), [app_protocol.md](../app_protocol.md)
  section 11
- **Why it's a guess:** "~20 s–1 min" and 3 retries are estimates.
- **Test:** update a 16-lamp trailer several times; record total time, failures per lamp, and how many
  retries each failure needed.
- **Decides:** the retry count, and the time shown to the user in the app.
- **Result:**

### T22. Critical alert silence period (not chosen yet)

- **Where:** [system_plan.md item 17](../system_plan.md#17-driver-alerts) ("a few minutes")
- **Test:** check with the client and a driver what is acceptable for a version-mismatch alarm.
- **Decides:** how long a silenced critical alert stays quiet before it returns.
- **Result:**

---

## G. Security

### T23. Cost of signed light packets with `(trip, count)`

- **Where:** [system_plan.md item 25](../system_plan.md#25-security) (decided 2026-12-08: one key per
  trailer, replay protection by trip number + packet count)
- **Why it's measured:** the decision assumed signing is small next to the 50 ms packet period and
  that the trip number adds only a few bytes. Neither has been measured.
- **Test:**
  - Time signing on the ICM and checking on an OTM with `esp_timer_get_time()` around each call, over a
    few thousand packets; record the average and the worst case.
  - Record the light packet's size with and without the signature and `(trip, count)`.
  - During T7, compare light-packet loss with signing on and off.
  - Check the OTM's one NVS write per trip happens at startup, not while driving.
  - Time the ECDH key exchange at pairing on both sides (key-pair generation and shared-secret
    calculation, decided 2026-12-08) and check pairing one lamp still feels quick in the app.
- **Decides:** nothing changes if the cost is small; write the measured numbers into system_plan
  item 25 to complete the decision record. If it's not small, revisit the signature length or method.
- **Result:**

---

## F. Decided by feel: check with a driver

These were decided on purpose (not technical guesses) and don't need a measurement. During the beta,
ask a driver or the client whether they feel right, and change them only if they don't:

| Value | Where |
|---|---|
| Bonding window after SW3: 30 s | [app_protocol.md](../app_protocol.md) section 4 |
| Identify blink: 2 Hz, 60 s timeout | `include/board_config.h`, [pairing.md](../pairing.md) |
| Pairing inactivity timeout: 10 min | [system_plan.md item 8](../system_plan.md) |
| Alert repeat: every ~30 s for ~5 min | [system_plan.md item 17](../system_plan.md#17-driver-alerts) |
| Status stream while diagnostics open: 1 s | [app_protocol.md](../app_protocol.md) section 6 |

---

## Not on this list (already have a source)

- Input divider 56 kΩ / 8.2 kΩ: ICM schematic.
- 16× averaging per input reading: ICM schematic note.
- ADC 12 dB attenuation: needed to measure up to ~16 V through the divider (~2.04 V at the pin).
- 16 lamps per ICM: ESP-NOW encrypted peer limit (system_plan item 25).
- Message, label and name lengths, bonded phone count: decisions recorded in
  [app_protocol.md](../app_protocol.md) section 12.

Not a test, but noticed while making this list: `CAB_MAX_PEERS` in `src/cab_wireless.c` is 20, the
docs say 16 lamps.
