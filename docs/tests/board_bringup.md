# Test: PCB bring-up (ICM and OTM)

Run on every new ICM and OTM board before loading the app firmware tests. Checks the power, every
pin the firmware uses, and the analog front ends, so a later firmware failure can be told apart from
a board fault. Most checks also work on the demo breadboard, which uses the same parts.

Values come from `docs/PCB schematics/In_Cab_Module.kicad_sch` and `On_Trailer_Module.kicad_sch`
and their notes. Pins are as in `include/board_config.h`.

## Equipment

- Bench power supply, 0–30 V with current limit
- Multimeter
- USB cable and a PC with PlatformIO
- Optional: oscilloscope
- The jumpers and LEDs listed in each part

## ICM

### Power (no ESP32 firmware needed)

Supply 12 V on J2 pin 1 (VBATT) and pin 2 (GND), current limit 200 mA.

- [ ] Idle current recorded: ____ mA (with BLE advertising after firmware is loaded: ____ mA).
- [ ] +3V3 (TP7) is 3.3 V ± 3 %.
- [ ] Rail LEDs: D2 (3V3) and D7 (12 V) on. D1 (VUSB) on only with USB plugged in.
- [ ] USB only (no 12 V): the board runs (D6/D8 diode-OR).
- [ ] Reverse the 12 V supply for 2 s at 200 mA limit: no damage, board works after (F1 / D5).

### Inputs (divider 56 kΩ / 8.2 kΩ, ADC1)

For each input, apply the voltage on the J2 pin and measure at the ESP32 pin.

| Input | J2 pin | GPIO | At 14.7 V expect | Measured |
|---|---|---|---|---|
| LH turn/stop | 5 | 10 | ≈ 1.88 V | |
| RH turn/stop | 3 | 9 | ≈ 1.88 V | |
| Park | 4 | 4 (after the PCB change; GPIO11 on Draft) | ≈ 1.88 V | |

- [ ] Then run `docs/tests/vehicle_inputs.md` (PSU sweep): ON above 7 V, OFF below 3 V, on every input.

### Outputs and button

Load the ICM firmware. The checks below use the alert code once it's built (demo step 4); until then,
use a short test sketch or the bench test that drives the pin.

- [ ] Buzzer (GPIO18 → Q1): sounds when driven high, silent at boot (R18 pull-down).
- [ ] Alert LED D3 (GPIO21): lights when driven high.
- [ ] SW3 (GPIO40): reads low when pressed (check the log or a test build).
- [ ] SW2 resets the board; holding SW1 (GPIO0) during reset enters download mode.

### Radio

- [ ] `docs/tests/ble_connect.md` part 2 passes (antenna on the RP-SMA bulkhead).

## OTM

### Power (no firmware needed)

Supply 12 V on J2 feed A (pin 4, GND pin 3) and feed B (pin 2, GND pin 1), 500 mA limit.

- [ ] +5V3 after the buck (U5): 5.31 V ± 3 % (adjustable part, divider 100k / 23.2k).
- [ ] +3V3 after the LDO (U4, AP2112K): 3.3 V ± 3 %.
- [ ] Feed A only, then feed B only: the board runs on each (SS56 diode-OR).
- [ ] Idle current recorded: ____ mA.

### Feed and supercap sense (ADC1)

| Signal | GPIO | Divider | At 12.0 V expect | At 14.7 V expect | Measured |
|---|---|---|---|---|---|
| Feed A | 4 | 10k / 1.5k | ≈ 1.57 V | ≈ 1.92 V | |
| Feed B | 5 | 10k / 1.5k | ≈ 1.57 V | ≈ 1.92 V | |
| Aux 12 V (J4) | 8 | 10k / 1.5k | ≈ 1.57 V | ≈ 1.92 V | |
| Supercap | 7 | 100k / 100k | half the cap voltage | | |

- [ ] With feed A unplugged, GPIO4 falls below 0.78 V (the 6 V "absent" threshold) while feed B
      keeps the board running: the OR diodes don't back-feed the sense.

### Supercap (PHV-5R4V155-R)

- [ ] From fully discharged, time until the cap reaches 4.0 V: ____ min (expected about 4 min).
- [ ] Remove both feeds: the board keeps running for ____ s (schematic note: 10–20 s).

### Lamp driver (TPS4H160B-Q1)

Use **LED** lamps: the current limit is about 1.0 A per channel (R19 = 2 kΩ), and an incandescent
bulb trips it. Details: the doc "OTM lamp driver review (TPS4H160B-Q1)",
https://claude.ai/artifact/Q7azL8rKiMihjmKSgFudFM

- [ ] With a lamp on each of OUT1–OUT3, driving GPIO11 / 12 / 13 high lights OUT1 / OUT2 / OUT3.
- [ ] `test_light_outputs` passes with jumpers instead of the driver inputs
      (`docs/tests/light_outputs.md`).
- [ ] FAULT (GPIO18) reads high with no fault (R14 pull-up).
- [ ] Lamp current: with DIAG_EN (GPIO15) high and the channel selected (SEH/SEL on GPIO17/16), CS on
      GPIO6 reads about 5 V/A × lamp current. Record per output: ____ / ____ / ____ V.

### Button and LEDs

- [ ] SW3 (GPIO40) reads low when pressed.
- [ ] Red LED (GPIO21) and green LED (GPIO37) light when driven high (GPIO37 doesn't exist on the
      N16R8 dev modules).

## Results

| Date | Board | Serial (MAC) | Tester | Power | Inputs / sense | Outputs | Notes |
|---|---|---|---|---|---|---|---|
| | | | | | | | |
