# Test: light_outputs (OTM lamp outputs)

Must pass before `light_outputs` is merged into `main`.
Code: `src/light_outputs.c` · Tests: `test/test_light_outputs/test_main.c`

## Equipment

- ESP32-S3 dev board (`esp32-s3-devkitc-1`) and USB cable
- 2 jumper wires
- Optional: 3 LEDs + 3 × ~330 Ω resistors, to watch the outputs

## Wiring

| From (output) | To (read-back input) | Signal |
|---|---|---|
| GPIO11 | GPIO1 | Running output |
| GPIO12 | GPIO2 | Right stop/turn output |
| GPIO13 | GPIO14 | Left stop/turn output |

Optional LEDs: GPIO11 → resistor → LED → GND, and the same for GPIO12 and GPIO13.
The backup output is not connected (`LIGHT_OUTPUT_PIN_BACKUP = -1`), so it isn't tested on pins.

## Run the automated tests

1. Wire the board as above and plug it in over USB.
2. In VS Code: PlatformIO sidebar → **otm_test** → **Test**, or in a terminal in the repo folder:
   ```
   pio test -e otm_test
   ```
3. Wait for it to finish (about 2 minutes; the timeout test alone takes ~61 s).
4. Every test should show **PASS**, ending with `17 Tests 0 Failures 0 Ignored`.

What the tests cover:

| Test | Checks |
|---|---|
| `test_before_init_returns_invalid_state` | Every function refuses to run before `init` |
| `test_init_all_off`, `test_init_twice_ok` | Init turns all outputs off; calling it twice is fine |
| `test_mask_*` | Decision logic for NONE, RUN, LEFT, RIGHT, RUN+LEFT, RUN+RIGHT, BACKUP |
| `test_set_mask_applies_immediately` | A new mask updates the outputs without a new packet |
| `test_get_current_returns_last_state` | Returns the last state given to `set()` |
| `test_set_single_*` | Rejects -1 and non-output pins; drives a valid pin |
| `test_identify_blinks_and_stop_restores` | 2 Hz blink, both outputs together, a `set()` during the blink is held, stop restores |
| `test_identify_restart_while_blinking` | Starting again while blinking is fine |
| `test_identify_times_out` | Blink stops on its own after 60 s and the outputs are restored |

## Visual check (with LEDs)

While `pio test -e otm_test` runs, watch the LEDs:

- [ ] All LEDs off right after the tests start
- [ ] During the identify tests, all LEDs blink together at about 2 per second
- [ ] During the timeout test, the LEDs blink for about a minute, then stop on their own
- [ ] After the timeout, the GPIO13 (left) LED stays on and the GPIO11 and GPIO12 LEDs stay off

## If a test fails

- **Read-back values all 0:** a jumper is missing or on the wrong pin (the read-back pins have
  pull-downs, so an open jumper reads 0).
- **Upload fails:** hold BOOT, tap RESET, release BOOT, then run `pio test -e otm_test` again.

## Results

| Date | Board | Tester | Automated (pass/fail) | Visual check (pass/fail) | Notes |
|---|---|---|---|---|---|
| 2026-11-30 | ESP32-S3 | Dylan | Pass (17/17) | Pass | |

