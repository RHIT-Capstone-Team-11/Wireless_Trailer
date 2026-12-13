# Test: light path (ICM inputs → OTM lamps)

Covers demo step 2 (`docs/demo_plan.md`, Order): the ICM sends the truck's lamp signals to every
paired OTM, and each OTM drives its lamp. Part 1 runs now on one dev module. Part 2 needs a paired
OTM, so it can run once pairing (step 3) is built. Rerun both on the PCBs.

Code: `src/light_sender.c`, `src/main.c`, `src/light_outputs.c`
Tests: `test/test_light_sender`, `test/test_light_outputs`

## Equipment

- 2 ESP32-S3 dev modules (or an ICM and an OTM PCB), USB cables
- 3 jumper wires; for part 2: 2 momentary buttons with 10 kΩ pull-downs, 2 LEDs with ~330 Ω resistors
- Optional: oscilloscope or logic analyzer, for the delay measurement in part 2

## 1. Automated tests (one board, three jumpers)

Same jumpers as `docs/tests/vehicle_inputs.md`: GPIO11 → GPIO10 (left), GPIO12 → GPIO9 (right),
GPIO13 → GPIO4 (park).

```
pio test -e icm_test -f test_light_sender
```

- [ ] Packets repeat every 50 ms with steady inputs (40 ± 1 in 2 s).
- [ ] Each change is sent within about 25 ms of the input changing, not at the next repeat.
- [ ] A 1.5 Hz blink for 3 s sends every on and every off.

OTM outputs (bench wiring in `docs/tests/light_outputs.md`):

```
pio test -e otm_test -f test_light_outputs
```

- [ ] Passes: right and left stop/turn are separate outputs, each following only its own signal.

## 2. Two boards (after step 3, pairing)

Wiring:
- **ICM:** a button from 3.3 V to GPIO10 (left) and one to GPIO9 (right), each with a 10 kΩ
  pull-down to GND.
- **OTM:** an LED and resistor on GPIO13 (left) and on GPIO12 (right). With the lamp driver, the lamp
  goes on OUT3 (left) or OUT2 (right).

Pair the OTM as **Left** in the app's Set up lamps screen.

- [ ] Press left: the OTM's left output turns on. Release: it turns off.
- [ ] Press right: nothing on this OTM (it follows left only).
- [ ] Tap left about twice a second for 10 s: the output follows every tap, with no missed or stuck
      blinks.
- [ ] Hold left, then power off the ICM: the OTM holds its last state (system_plan item 11).
- [ ] Power the ICM back on: the OTM follows the buttons again within 2 s, without being re-paired.
- [ ] Power-cycle the OTM: it comes back following the ICM without being re-paired.
- [ ] Optional, with a scope on GPIO10 (ICM) and GPIO13 (OTM): the delay from button to output is
      under 50 ms. Record it with and without the phone connected (system_plan item 3).

## If a test fails

- **No packets counted:** check the jumpers; `test_vehicle_inputs` must pass first.
- **OTM never follows:** the OTM log should say `Paired: following ICM …` with the ICM's MAC. If it
  says `Not paired`, pairing didn't save. If both boards log `Ignored packet with protocol 0x..`, one
  of them runs older firmware: reflash both.

## Results

| Date | Boards | Tester | Part 1 | Part 2 | Delay (no phone / phone) | Notes |
|---|---|---|---|---|---|---|
| | | | | | | |
