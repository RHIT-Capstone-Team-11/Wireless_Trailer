# Test: ICM Bluetooth and the app's connect sequence

Covers the demo foundation and step 1 (`docs/demo_plan.md`, Order): the reply builder, the ESP-NOW
packet checks, the BLE command worker and the replies to `VERSION`, `TIME`, `LIST`, `ALERTS`,
`STATUS`. Run it on a dev module now, and again on each ICM PCB.

Code: `src/text_line.c`, `include/comm_protocol.h`, `src/cab_wireless.c`, `src/icm_ble.c`
Tests: `test/test_text_line`, `test/test_comm_protocol`, `test/test_cab_wireless`

## Equipment

- ESP32-S3 dev module or ICM PCB, USB cable
- Phone with **nRF Connect** (free, iOS or Android)
- Phone with the Wire[Less] app (development build), for part 3

## 1. Automated tests (no wiring)

`test_cab_wireless` erases the board's saved lamps, name and trip number. Use a bench board.

```
pio test -e icm_test -f test_text_line -f test_comm_protocol -f test_cab_wireless
```

- [ ] `test_text_line` passes: numbers, MACs, signals, `ERR`/`FAIL` lines, the 128-byte limit, signal
      parsing.
- [ ] `test_comm_protocol` passes: a packet from another protocol version is reported as a mismatch,
      not dropped as invalid.
- [ ] `test_cab_wireless` passes: every connect-sequence reply matches `app_protocol.md`; the peer list
      survives 3 s of one task adding and removing peers while another reads and sends.

## 2. nRF Connect (real Bluetooth)

Flash the ICM firmware: `pio run -e icm -t upload`, then `pio device monitor`.

- [ ] The boot log shows `BLE host task started`, then `BLE advertising started as "New Trailer XXXX"`.
- [ ] nRF Connect's scanner lists **New Trailer XXXX**. Its manufacturer data is `FFFF` followed by
      the ICM's MAC.
- [ ] Connect. Open the service `09DE76EE-…`. Subscribe to Events (`0867A3A6-…`). The phone asks to
      pair: accept.
- [ ] Write each command to Command (`08AFCD29-…`) as UTF-8 text and check the Events reply:

| Write | Expected reply |
|---|---|
| `VERSION` | `VERSION <firmware> 1 <MAC>`, e.g. `VERSION 2026.12.08 1 AA:BB:CC:DD:EE:FF` |
| `TIME 1765600000` | `OK TIME <trip> <uptime_s>`; uptime grows between tries |
| `LIST` | `LIST 0` (no lamps yet) |
| `ALERTS` | `ALERTS 0` |
| `STATUS` | `STATUS 0` |
| `HELLO` | `ERR HELLO UNKNOWN` |
| `TIME abc` | `ERR TIME BAD_FORMAT` |

- [ ] Disconnect: the log shows `BLE disconnected`, and the ICM shows up in the scanner again.
- [ ] Power-cycle the ICM and reconnect: no pairing prompt this time (the bond was saved).

## 3. The app

In the app: Preferences, turn **off** "Use simulated trailer". Home → Connect.

- [ ] The app connects within 15 s and shows **Connected** and "No lamps set up yet".
- [ ] Disconnect and connect again three times: it connects every time.

## If a test fails

- **No `BLE host task started`:** Bluetooth isn't on in the build. Delete `sdkconfig.icm` and rebuild,
  so `sdkconfig.defaults.icm` is applied.
- **Subscribing fails or no pairing prompt:** remove the ICM from the phone's Bluetooth settings and
  try again.
- **A command gets no reply:** check the serial log for `BLE msg keyword=…`. If it's there, the reply
  failed to send (logged as `Reply … not sent`).

## Results

| Date | Board | Tester | Part 1 | Part 2 | Part 3 | Notes |
|---|---|---|---|---|---|---|
| | | | | | | |
