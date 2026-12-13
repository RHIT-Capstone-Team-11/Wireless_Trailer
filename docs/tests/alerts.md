# Test: alerts, buzzer, LED and silence button

Covers demo step 4b (`docs/demo_plan.md`, Order): the ICM's active alerts (system_plan items 11-15, 17,
23; `docs/app_protocol.md` section 8), the buzzer and LED patterns (decision 6), and SW3 to silence.

Code: `src/icm_alerts.c` (list, sounds, LED, button), `src/cab_wireless.c` (`evaluate_alerts`, `ALERTS`,
`SILENCE`)
Tests: `test/test_icm_alerts` (list and sounds), `test/test_cab_wireless` (alerts follow the lamp)

## Equipment

- ICM and 2 OTM dev modules (paired, see `docs/tests/pairing.md`), the app, a multimeter
- Buzzer on GPIO18, alert LED D3 on GPIO21, SW3 on GPIO40 (`docs/tests/board_bringup.md`)

## 1. Automated tests

```
pio test -e icm_test -f test_icm_alerts
pio test -e icm_test -f test_cab_wireless
```

No wiring needed.

- [ ] `test_icm_alerts` passes: the urgent, warning and critical patterns at their edges (150 ms on /
      100 ms off for 3 s every 30 s, 5 minutes then stop); one `ALERT` per new alert or level change;
      `CLEAR` only when active; identity is type + MAC + detail; the table holds 24; silence stops the
      buzzer but not the alert; a silenced critical sounds again after 5 minutes, a silenced urgent
      doesn't.
- [ ] `test_cab_wireless` passes, including `test_alerts_follow_the_lamp` (feed B lost and back, link
      lost and back, `SILENCE` replies).

## 2. Two OTMs, ICM and the app

Alerts the app should show, and what to do to cause each one. Record the time from cause to alert.

- [ ] Feed A or B off on one OTM: `FEED_LOST` warning, detail = the missing feed. Back: it clears.
- [ ] Both feeds off on one OTM: `LAMP_POWER_LOST` urgent at once. Back: it clears.
- [ ] Both feeds off on both OTMs within 2 s: `UNPLUGGED` urgent replaces the two `LAMP_POWER_LOST`.
- [ ] Unplug one OTM's USB (no supercap): `LAMP_SILENT` info after 1 s, warning after 3 s.
- [ ] Switch off every OTM: `LINK_LOST` urgent; no `LAMP_SILENT` while it lasts.
- [ ] Boot the ICM with one saved OTM off: `LAMPS_MISSING` warning 10 s after power-up, detail `1/2`;
      it clears when the OTM checks in.
- [ ] Flash an OTM with a different `COMM_PROTOCAL_VERSION`: `VERSION_MISMATCH` critical for that lamp.
- [ ] REMOVE a lamp that has an alert: its alerts clear.

## 3. Buzzer, LED and button (listen and watch)

- [ ] Info alert only: LED steady, no sound.
- [ ] Warning: two short beeps every 30 s for 5 minutes, then quiet; LED flashes at 1 Hz.
- [ ] Urgent: 3 s of fast pulsing every 30 s for 5 minutes, then quiet; LED flashes.
- [ ] Critical: continuous until fixed or silenced.
- [ ] SW3 pressed while sounding: all sounding alerts go quiet, the LED stays on while they remain, the
      app gets `SILENCED`; a silenced critical sounds again after 5 minutes.
- [ ] `SILENCE` from the app silences the same way.
- [ ] No alerts: buzzer off, LED off.

## Results

| Date | Boards | Tester | Part 1 | Part 2 | Part 3 | Notes |
|---|---|---|---|---|---|---|
| | | | | | | |
