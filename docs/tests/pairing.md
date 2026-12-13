# Test: pairing, removing and resetting lamps

Covers demo step 3 (`docs/demo_plan.md`, Order): `PAIR START`, `FOUND`, `FLASH`, `LABEL`, `DONE`,
`PAIR CANCEL`, `REMOVE`, `REMOVE ALL` on the ICM; `PAIR_RESP` / `PAIR_ACK`, `BOOT_INFO`, `UNPAIR` and
the SW3 button on the OTM. Run on two dev modules now, and again on an ICM and OTM PCB.

Code: `src/cab_wireless.c` (ICM), `src/otm_pairing.c` and `src/trailer_wireless.c` (OTM)
Tests: `test/test_cab_wireless` (ICM), `test/test_otm_pairing` (OTM)

## Equipment

- 2 ESP32-S3 dev modules (one ICM, one OTM) or the PCBs, USB cables
- On the OTM: an LED and ~330 Ω resistor on GPIO13 (left) and GPIO12 (right), and a push button from
  GPIO40 to GND (SW3; the firmware turns on the pull-up)
- Phone with the Wire[Less] app (development build), and nRF Connect

## 1. Automated tests (each board on its own, no wiring)

Both erase the board's saved settings. Use bench boards.

```
pio test -e icm_test -f test_cab_wireless
pio test -e otm_test -f test_otm_pairing
```

- [ ] `test_cab_wireless` passes (~30 s), including the pairing tests: `FOUND` once per lamp, `FLASH`
      and `LABEL` reply `NOT_REACHED` with no OTM there, `LABEL` saves the lamp when `PAIR_ACK`
      arrives, bad signals / labels / MACs are refused, `DONE` / `PAIR CANCEL` / `REMOVE` / `REMOVE ALL`.
- [ ] `test_otm_pairing` passes: `FLASH` blinks, `PAIR_RESP` saves the ICM and signals and stops the
      blink, other ICMs are ignored once paired, `UNPAIR` forgets, the pairing survives a reload.

## 2. Two boards with the app

Flash both: `pio run -e icm -t upload` and `pio run -e otm -t upload`. Open both serial monitors.
In the app, connect to the ICM (Preferences: "Use simulated trailer" off).

### Pair

- [ ] The OTM log says `Not paired: in pairing mode`.
- [ ] Home → **Set up lamps**. Within a few seconds the OTM appears as "Lamp xx:xx" with a signal
      strength.
- [ ] Tap it: both OTM LEDs blink at 2 Hz, and the app shows it as blinking.
- [ ] Name it `left tail`, choose **Running + Left**, Save. Within 5 s the app shows it under "Set up";
      the OTM LEDs stop blinking; the OTM log says `Paired to <ICM MAC>, signals 0x05`.
- [ ] Tap **Done**. Home lists the lamp under Running and Left, online.
- [ ] The light path works now: run `docs/tests/light_path.md` part 2.

### Survives power cycles

- [ ] Power-cycle the OTM: its log says `Paired: following ICM …`, and it follows the ICM again.
- [ ] Power-cycle the ICM, reconnect the app: the lamp is still listed. Home shows its firmware
      version in the lamp's status (from `BOOT_INFO`) once the OTM has booted after the ICM.

### Cancel and blink choice

- [ ] Factory-reset the OTM with its button (below), open Set up lamps, tap the lamp, then tap
      **Cancel**: the blinking stops and nothing is saved.
- [ ] With two unpaired OTMs (if available), tap one then the other: only the second one blinks.

### Remove

- [ ] With the OTM powered, remove it (`REMOVE <MAC>` from the app's debug screen, or nRF Connect):
      the reply is `OK <MAC>`, and the OTM log says `ICM forgotten: in pairing mode`.
- [ ] Pair it again, power the OTM off, remove it: the reply is `OK <MAC> NOT_REACHED`. Power the OTM
      on: it still follows its old pairing until its button is pressed.
- [ ] `REMOVE ALL` with two lamps: one `OK` line per lamp, then `OK ALL`; `LIST` is `LIST 0`.

### OTM button (SW3)

- [ ] With the OTM paired, press SW3 once: its log says `Button: forgetting the ICM`, then
      `ICM forgotten: in pairing mode`; it shows up in Set up lamps again.
- [ ] Holding the button down does it once, not repeatedly.
- [ ] Pair it again: `LABEL` succeeds (the ICM replaces its old record for that MAC).

### Timeout (optional, 10 minutes)

- [ ] Open Set up lamps and leave it: after 10 minutes with no taps the app shows "Setup ended after
      10 minutes with no activity" (`PAIR ENDED TIMEOUT`).

## Not built yet

- `LOST <MAC>` (a found lamp that stopped broadcasting) and `FAIL <MAC> NOT_SELECTED` (the 60 s blink
  ran out): the OTM still stops blinking on its own after 60 s.
- `LABEL` on a paired lamp outside pairing (renaming, item 4): replies `ERR LABEL NOT_NOW`.
- Pairing doesn't end when the phone disconnects; it ends after 10 minutes instead (item 8).
- Link keys are zeros (security, item 25).

## Results

| Date | Boards | Tester | Part 1 | Part 2 | Notes |
|---|---|---|---|---|---|
| | | | | | |
