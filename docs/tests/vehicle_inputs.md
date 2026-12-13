# Test: vehicle_inputs (ICM inputs)

Must pass before `vehicle_inputs` is merged into `main`.
Code: `src/vehicle_inputs.c` · Tests: `test/test_vehicle_inputs/test_main.c`

Two parts: **automated tests** (on/off, callback, timing, threshold math) and a **PSU sweep** that
checks the real ADC, calibration and divider at truck voltages. No ICM board is needed: a dev board
with breadboard dividers stands in for it.

## Equipment

- ESP32-S3 dev board (`esp32-s3-devkitc-1`) and USB cable
- 3 jumper wires
- For the PSU sweep:
  - Adjustable bench power supply (0–15 V)
  - 3 × 56 kΩ and 3 × 8.2 kΩ resistors (the ICM schematic's input divider; 1 % if available)
  - Multimeter

## Wiring

### Automated tests

| From (output) | To (input) | Signal |
|---|---|---|
| GPIO11 | GPIO10 | Left |
| GPIO12 | GPIO9 | Right |
| GPIO13 | GPIO4 | Park / running |

Each jumper goes **straight to the input pin**, so the input sees 0 V (off) or 3.3 V (on). The
breadboard dividers can stay in place; keep the PSU off or at 0 V during these tests.

### PSU sweep: one divider per input

```
PSU + ──[ 56k ]──┬── input pin (GPIO10, GPIO9 or GPIO4)
                 │
               [ 8.2k ]
                 │
PSU − ───────────┴── ESP32 GND
```

- **Set the PSU to 15 V maximum and a low current limit (e.g. 50 mA) before connecting.** At 14.4 V
  the pin sees about 1.84 V. A much higher voltage can damage the pin.
- The PSU ground must be connected to the ESP32 ground.
- To sweep all three inputs at once, give each its own divider and connect all three to the PSU.
- If you build the dividers with other values (e.g. 10 kΩ / 2.2 kΩ), change
  `VEHICLE_INPUT_DIVIDER_R_TOP_OHM` / `_R_BOTTOM_OHM` in `include/board_config.h` to match, or the
  thresholds will be wrong. `test_truck_mv_conversion` is skipped with other values.

## Run the automated tests

1. Wire the jumpers as above and plug the board in over USB.
2. In VS Code: PlatformIO sidebar → **icm_test** → **Test**, or in a terminal in the repo folder:
   ```
   pio test -e icm_test
   ```
3. Every test should show **PASS**, ending with `14 Tests 0 Failures 0 Ignored`.

What the tests cover:

| Test | Checks |
|---|---|
| `test_before_init_reads_all_off` | Before init: reads all off; registering a callback is allowed |
| `test_init_all_off`, `test_init_twice_ok` | Init succeeds, reads all off with inputs low; calling it twice is fine |
| `test_left_only`, `test_right_only`, `test_running_only` | Each input turns on and off by itself, without affecting the others |
| `test_combinations` | Turn + running, both turns + running, both turns |
| `test_callback_once_per_change` | Callback fires once per change with the new state, not while inputs are steady; two signals changing together = one call |
| `test_callback_null_stops_calls` | Registering NULL stops the callback |
| `test_change_seen_within_two_samples` | A change is reported within two sample periods (≤ 13 ms at 5 ms sampling) |
| `test_truck_mv_conversion` | Pin voltage → truck voltage through 56k / 8.2k (e.g. 1000 mV → 7829 mV) |
| `test_hysteresis_turns_on_above_on_threshold` | Turns on only **above** 7 V |
| `test_hysteresis_turns_off_below_off_threshold` | Turns off only **below** 3 V |
| `test_hysteresis_band_keeps_state` | Between 3 V and 7 V, the input keeps its previous state |

## PSU sweep

Checks the real ADC, its calibration and the divider together.

1. Remove the jumpers. Wire the dividers and PSU as above, PSU output at 0 V.
2. Flash the ICM firmware and open the serial monitor:
   ```
   pio run -e icm -t upload -t monitor
   ```
   The log shows `VEHICLE_INPUTS: Initialized, sampling every 5 ms`. Each time an input changes it
   logs, e.g., `LEFT ON at 7034 mV` (the truck-side voltage it measured).
3. **Turn on:** raise the PSU slowly from 0 V. Note the PSU voltage (multimeter) when each input logs
   `ON`.
4. **Hysteresis:** lower the PSU slowly to about 5 V. Inputs must **stay ON** (no log lines).
5. **Turn off:** keep lowering. Note the voltage when each input logs `OFF`.
6. **No flicker:** hold the PSU at about 5 V for 30 s. There must be no `ON`/`OFF` lines.
7. **Accuracy:** at 12.0 V, raise to just above and below a threshold a few times and compare the
   logged mV with the multimeter.

Pass:

- [ ] Each input turns **ON at 7 V ± 0.4 V**
- [ ] Each input turns **OFF at 3 V ± 0.3 V**
- [ ] Inputs stay ON between 3 V and 7 V on the way down, and stay OFF between 3 V and 7 V on the way up
- [ ] No ON/OFF lines while the PSU is held steady
- [ ] Logged mV within about 5 % of the multimeter reading
- [ ] No `no ADC calibration` warning at startup (if it appears, the sweep can still pass, but note it)

## If a test fails

- **An input never turns on:** jumper missing or on the wrong pin. The input pins are GPIO10 / GPIO9 /
  GPIO4.
- **`Init failed` / `is on ADC2`:** an input pin in `board_config.h` isn't an ADC1 pin (GPIO1–10).
- **Thresholds off by about 30 %:** the breadboard divider doesn't match `board_config.h`.
- **Upload fails:** hold BOOT, tap RESET, release BOOT, then run the command again.

## Results

| Date | Board | Tester | Automated (pass/fail) | PSU sweep (pass/fail) | ON / OFF measured | Notes |
|---|---|---|---|---|---|---|
| 2026-12-07 | ESP32-S3 dev board (COM3) | rhit-christdn | Pass (14/14) | Pass | PSU display at the switch points within the limits (ON 7 V ± 0.4, OFF 3 V ± 0.3), per tester. Logged ON 7038–7101 mV, OFF 2959–2998 mV (slow sweeps) | `pio test -e icm_test`, jumpers GPIO11→5, 12→3, 13→4. First run on hardware. PSU sweep: reference was the PSU's own display (no DMM). ON only above 7 V and OFF only below 3 V on every crossing, no chatter in the 3–7 V band, no flicker, channels within ~1 % (RUNNING ~0.8 % high), 154 s with no restarts. 2026-12-08: no `no ADC calibration` warning at boot (checked on the 16 MB dev board, COM4, after the flash layout change). |
