# Demo Plan (week of 2026-12-14)

What has to be built so the app, the ICM and two OTMs work together for the demo.

- **Status:** PROPOSED 2026-12-12. Nothing here is built yet. Decisions 1, 2 and 3 are DECIDED.
- **Based on:** firmware `main` at `678cd7f` (Chase's BLE skeleton, 2026-12-10) and app `main` at
  `7619704` (Uche's Home UI updates, 2026-12-11).
- **Status key:** same as [system_plan.md](system_plan.md): `DECIDED` · `PROPOSED` · `OPEN`.

## Demo goal

1. The app connects to the ICM and shows it.
2. The app shows the ICM's two paired OTMs.
3. A symbolic left and right turn signal can be set.
4. When a signal is set, the matching OTM turns on: one OTM follows `LEFT`, the other `RIGHT`.

### Demo script

1. Power the ICM and both OTMs (already paired, decision 3).
2. App → Connect. Home shows the trailer name, a Left lamp and a Right lamp, both online.
3. Set Left: the left OTM blinks. Set Right: the right OTM blinks. Set Off: both stop.
4. Optional: unplug one OTM and show it go offline (needs `STATUS` events, decision 2).

## Where things stand

### Already works

- **ICM:**
  - `vehicle_inputs` reads left, right and park (bench-tested).
  - `app_config` stores lamps, labels and signals.
  - BLE skeleton (`icm_ble.c`, `cab_wireless.c`): advertising, the GATT service with the
    [app_protocol.md](app_protocol.md) UUIDs, and splitting a command into keyword and arguments.
- **OTM:** `light_outputs` has the signal mask and the identify blink. ESP-NOW receives
  `LIGHT_DATA` and `FLASH`.
- **App:**
  - The full protocol client and the real BLE transport, native and web.
  - Home lists lamps grouped Running / Left / Right, with online state.
  - The debug screen can send raw commands.
  - The mock can be switched off in Preferences.

### What blocks the demo

1. **BLE is compiled out.** The generated `sdkconfig.icm` has `# CONFIG_BT_ENABLED is not set`, and
   nothing in the repo turns it on. So `icm_ble.c` builds as the empty stub and the app can't see the
   ICM. That file has never been compiled with BLE on.
2. **No BLE command does anything yet.** Every handler in `on_ble_cmd_recv` is empty, so nothing
   replies. The app's connect sequence (`VERSION`, `TIME`, `LIST`, `ALERTS`, `STATUS`) times out on
   the first command.
3. **The ICM never sends light packets.** `main.c` doesn't register a `vehicle_inputs` callback, and
   nothing sends `COMM_MSG_LIGHT_DATA`.
4. **The OTM never drives its lamps.** `main.c` never connects received light packets to
   `light_outputs_set`.
5. **ESP-NOW pairing is half done.**
   - Nothing calls `trailer_wireless_start_pairing`.
   - The ICM never sends `PAIR_RESP`.
   - No message carries the signal mask.
   - Neither board loads its pairing from `app_config` at boot.
6. **Nothing can set a "symbolic" turn signal.** The protocol has no command for it.

## Plan

### Firmware: ICM Bluetooth (builds on Chase's skeleton)

- **F1. Turn on NimBLE for the ICM only.**
  - Add `sdkconfig.defaults.icm` with `CONFIG_BT_ENABLED=y`, `CONFIG_BT_NIMBLE_ENABLED=y` and
    `CONFIG_BT_NIMBLE_NVS_PERSIST=y`.
  - Load it from `[env:icm]` with
    `board_build.cmake_extra_args = -DSDKCONFIG_DEFAULTS=...`. This PlatformIO hook is unverified;
    test it.
  - Delete the local `sdkconfig.icm` so it regenerates, then fix the first-compile errors.
- **F2. Command worker.** The BLE write callback runs on the NimBLE host task, and `LABEL` can wait
  up to 15 s for an OTM. Copy each command into a static FreeRTOS queue, handle it in a cab task, and
  reply with `icm_ble_send_event`.
- **F3. Command handlers for the demo:**
  - `VERSION <FIRMWARE_VERSION> 1 <serial>`
  - `OK TIME <trip> <uptime_s>`
  - `LIST`, built from `app_config` lamps and `cab_wireless_peer_connected`
  - `ALERTS 0` until the alerts are built (F8)
  - `STATUS` (decision 2)
  - The pairing set (F5)
  - `ERR <CMD> UNKNOWN` for everything else. Today an unknown command gets no reply, so the app
    waits 5 s.
  - `REMOVE` is optional but useful for resetting between rehearsals.
- **F4. `FOUND <MAC> <RSSI>`** when an OTM's pairing request is first heard. `LOST` is optional.
- **Simplification:** the SW3 bonding window is not built, so any phone can bond.

### Firmware: ESP-NOW pairing and lights

- **F5. Pairing.**
  - **Protocol change:** add `signals` to `pair_info` and bump `COMM_PROTOCAL_VERSION` to 0x03.
    Both boards must be reflashed.
    - The same 0x03 bump also replaces the telemetry payload's old `lamp_fault` / `battery_mv`
      with the system_plan item 16 status fields: feed A and B present, a lamp fault flag per output,
      supercap voltage and firmware version.
  - **OTM boot:** if a pairing is saved, call `trailer_wireless_set_cab` and set the mask. Otherwise
    start pairing.
  - **`FLASH <MAC>`:** add the OTM as a temporary peer and send `COMM_MSG_FLASH`.
  - **`LABEL`:**
    1. The ICM sends `PAIR_RESP` with the signals.
    2. The OTM calls `app_config_save_pairing` (keys zeroed until item 25), sets its mask, stops
       identify and sends `PAIR_ACK`.
    3. The ICM calls `app_config_add_lamp` and `cab_wireless_add_peer`, then replies `OK <MAC>`. If
       the OTM doesn't answer, it replies `FAIL <MAC> NOT_REACHED`.
  - **ICM boot:** add every saved lamp as an ESP-NOW peer.
- **F6. Light path.**
  - **ICM:** send a light packet when an input changes, plus a repeat every 50 ms (item 10).
  - **OTM:** register the light callback and call `light_outputs_set`.
  - **OTM `main.c`:** wrap `trailer_wireless_init` in `restart_if_failed`. Its return value is
    currently ignored.
- **F7. Demo signal source** (decision 1).

### Firmware: alerts

- **F8. Every alert in the firmware before the demo (DECIDED 2026-12-12).**
  - Covers the whole catalogue in [app_protocol.md](app_protocol.md) section 8.2:
    - `VERSION_MISMATCH`
    - `UNPLUGGED`
    - `LAMP_POWER_LOST`
    - `LINK_LOST`
    - `FEED_LOST`
    - `LAMP_FAULT`
    - `LAMP_SILENT`
    - `LAMPS_MISSING`
  - **ICM:**
    - Keep an active-alert list.
    - Send `ALERT` when an alert starts and `CLEAR` when it ends.
    - Reply to `ALERTS` with the active list.
    - Handle `SILENCE` and send `SILENCED`.
  - **Version check, for `VERSION_MISMATCH`:** the receive callbacks drop any packet that isn't
    exactly `sizeof(trailer_message_t)` (`src/cab_wireless.c` `on_data_recv`), and
    `comm_validate_message` in `include/comm_protocol.h` drops a different protocol number. The
    ICM never sees a mismatched packet, so it can't raise the alert. A layout change usually changes
    the size and the checksum span, so the version must be read before those checks:
    1. Check the length covers the first header bytes, then the ID, then the protocol number.
    2. If the number differs, and the packet is from a paired MAC, record the mismatch for that MAC
       and raise `VERSION_MISMATCH`. Skip the size and checksum checks: the layout is unknown.
    3. If the number matches, run the size and checksum checks as today.
    4. Never act on a mismatched packet's contents. The OTM still ignores light packets with the
       wrong number and holds its last state (system_plan item 23).
    - Decided 2026-12-13 (decision 7 below, changed the same day): the alarm is raised from any packet
      a paired OTM sends with a different protocol number; the packet itself is never acted on.
  - **The app already handles all of these:** `constants.ts`, `describe.ts`, `messages.ts`,
    `TrailerStatus.tsx` and `notifications/history.ts` at app `main` `7619704`. No app work is
    needed.
  - **What the breadboard needs to trigger them:**
    - `UNPLUGGED`, `LAMP_POWER_LOST` and `FEED_LOST`: the schematic's supercap and feed sense
      circuits on each OTM (see decision 2). `FEED_LOST` needs two separately switched feeds.
    - `LAMP_FAULT`: the lamp driver's fault line, `ST3_FAULT_N` on GPIO18 (see Hardware check).
      **Left out of the demo for now** (decision 9 below).
    - `VERSION_MISMATCH`: flash one OTM with a different protocol version.
    - `LINK_LOST`, `LAMP_SILENT`, `LAMPS_MISSING`: unplug OTMs, or power them off before the ICM
      starts. No extra hardware.

### Firmware decisions (2026-12-13)

| # | Decision | Choice |
|---|---|---|
| 1 | Where the Bluetooth config goes | ICM-only defaults file, `sdkconfig.defaults.icm`, loaded by `[env:icm]` (F1). The PlatformIO hook is unverified |
| 2 | Firmware version from the OTM | Not in the 1 s status. The OTM sends it in a message at boot and at pairing, and the ICM keeps it for the `STATUS` line's `FW` field |
| 3 | `POWER_LOST` acknowledgment | The ESP-NOW radio ack: the OTM stops resending once a `POWER_LOST` send reports success. No new message type |
| 4 | Feed present / absent | On above 9 V, off below 6 V (1.17 V / 0.78 V at the pin). **For now:** mark them in `board_config.h` to tune later |
| 5 | `UNPLUGGED` vs `LAMP_POWER_LOST` | Raise `LAMP_POWER_LOST` at the first report. If every other heard lamp reports within 2 s, clear those and raise one `UNPLUGGED` |
| 6a | Urgent beep | Fast pulsing for 3 s (150 ms on / 100 ms off), repeated about every 30 s for 5 min (system_plan item 17) |
| 6b | Silenced critical alert | Stays quiet for 5 min, then sounds again until fixed |
| 7 | When `VERSION_MISMATCH` is checked | **Changed 2026-12-13:** from any packet a paired OTM sends with a different protocol number. The packet is still never acted on. First decided as "only the boot / pairing message", but a packet from another layout can't be recognized as the boot message: only bytes 0 (ID) and 2 (protocol number) are fixed across layouts, not the message type |
| 8 | Resetting OTMs between rehearsals | Both: a new `UNPAIR` ESP-NOW message sent on `REMOVE`, and the OTM's SW3 button (GPIO40) clearing its pairing |
| 9 | Lamp fault | Left out of the demo firmware for now. The datasheet review and the hardware issues it found are in the doc "OTM lamp driver review (TPS4H160B-Q1)": https://claude.ai/artifact/Q7azL8rKiMihjmKSgFudFM |
| 10 | iOS build: development or preview | **OPEN** |

### App

- **A1. Development build** on the demo phone. `react-native-ble-manager` doesn't run in Expo Go.
  Chrome's Web Bluetooth (`ble.web.ts`) is the fallback.
  - **2026-12-13:** the team's Apple developer account is set up, so an iOS development build can be
    signed and installed.
  - iOS browsers don't support Web Bluetooth, so the fallback has to be Chrome on a laptop or an
    Android phone.
- **A2.** Turn off "Use simulated trailer" in Preferences.
- **A3. Pairing works today** from the debug screen's raw commands: `PAIR START`, `FLASH`, `LABEL`,
  `DONE`. The lamp setup screen (milestone M4) isn't needed for the demo.
- **A4. Left / Right / Off buttons on Home** (if decision 1 goes that way). Add the `DEMO` command to
  `messages.ts` and `client.ts`.

## Decisions needed

### 1. How the turn signal is set

**Status:** DECIDED 2026-12-12

- **Decision:** physical buttons or a lever switch on the breadboard, wired to the ICM's left and
  right inputs (GPIO10 / GPIO9, per the ICM schematic; see Hardware check). No protocol change, so
  F7 is wiring only and A4 is not needed.
- **Blinking (DECIDED 2026-12-12):** momentary buttons, pressed by hand to blink. No firmware flasher;
  the ICM passes the input straight through, same as on the truck (system_plan item 18).
- **Not chosen:** Left / Right / Off buttons in the app send a new `DEMO <LEFT|RIGHT|OFF>` command.
  - It is compiled into the ICM only with `-DDEMO_MODE`, and documented in
    [app_protocol.md](app_protocol.md) as outside protocol 1.
  - The ICM blinks the chosen signal at 1.5 Hz, which is inside FMVSS 108's 60–120 flashes per
    minute.
  - It goes through the same path as the real inputs.
- **Chosen alternative, with no protocol change:** two toggle switches on the ICM's left and right inputs
  (GPIO10 / GPIO9) through the dividers. The app then shows the lamps but not the control.

### 2. The `STATUS` feeds field

**Status:** DECIDED 2026-12-12

- **Decision:** every OTM measures its own supply, so `FEEDS` is a real reading with no
  demo-only code. Unplugging an OTM must show up in the app live (demo script step 4).
- **Hardware, per OTM (updated 2026-12-13):** the OTM schematic's own power and sense circuits,
  built on the breadboard (`docs/PCB schematics/On_Trailer_Module.kicad_sch`):
  - Feed A and B sense: 10k/1.5k dividers into GPIO4 and GPIO5, tapped before the SS56 OR diodes.
  - Supercap: PHV-5R4V155-R (1.5 F, 5.4 V), charged through 100 Ω and ORed onto 5 V through a
    BAT60A, with the AP2112K-3.3 LDO after it. Cap voltage sense 100k/100k into GPIO7.
  - The schematic note says the supercap keeps the ESP32 alive for 10–20 s to report.
  - The handoff notes say it takes about 4 minutes to charge enough to be useful. Power the OTMs
    early before the demo.
  - Earlier this section had a plain cap on the dev module's supply, sized from its regulator
    dropout. That is replaced by the schematic's circuit.
- **Mechanism**, following system_plan items 15 and 16:
  - **OTM:** send a status report every 1 s with the measured feeds, using the telemetry message and
    `trailer_wireless_send_status`. Send one at once when the supply drops.
  - **ICM:** track the ESP-NOW acks on the light packets to each OTM (`on_data_sent`). After 1 s
    with no ack, mark it `OFFLINE`, send `STATUS <MAC> OFFLINE ...` and raise `LAMP_SILENT` as
    INFO. At 3 s, upgrade it to WARNING (system_plan item 15). When it acks again, send `ONLINE`.
    Pass the feeds through to the app's `STATUS` line.
- **Not chosen:** a `DEMO_MODE`-only placeholder where the ICM reports `AB` for any OTM it can hear.
  It was dropped once the cap made a real reading possible.

### 3. Pair live or beforehand

**Status:** DECIDED 2026-12-12

- **Decision:** pair the OTMs before the demo, and keep `REMOVE` plus re-pairing for rehearsals.

## Hardware check

- **2026-12-12:** the PCBs aren't built yet. The demo uses ESP32-S3 dev modules on a breadboard: one
  ICM and two OTMs.
- **2026-12-13:**
  - The dev modules are ESP32-S3 N16R8: 16 MB flash, 8 MB octal PSRAM.
    - GPIO35–37 are taken by the PSRAM and can't be used.
    - The firmware's 8 MB partition layout fits; the other 8 MB of flash goes unused.
  - The breadboard circuits use the components from the PCB schematics.
- **OTM pins (2026-12-13):** the breadboard uses the OTM PCB's pins, from
  `docs/PCB schematics/On_Trailer_Module.kicad_sch`, so the firmware doesn't change when the boards
  arrive:

  | Function | GPIO | On the PCB |
  |---|---|---|
  | Right stop/turn | 12 | TPS4H160 IN2 → OUT2 |
  | Left stop/turn | 13 | TPS4H160 IN3 → OUT3 |
  | Running | 11 | TPS4H160 IN1 → OUT1 |
  | Feed A sense | 4 | 10k/1.5k divider |
  | Feed B sense | 5 | 10k/1.5k divider |
  | Supercap voltage | 7 | 100k/100k divider |
  | Lamp fault | 18 | `ST3_FAULT_N`, active low, 10k pull-up |
  | Driver diagnostics | 15 / 16 / 17 | `DIAG_EN` / `SEL` / `SEH` |
  | Lamp current | 6 | `CS` |

  - **Lamp driver (2026-12-13):**
    - At least one OTM uses the TPS4H160 with a real 12 V lamp on the breadboard. A real fault
      comes from the driver.
    - The other OTM uses the driver too, or an LED with a series resistor straight on its
      stop/turn GPIO. Not decided yet.
    - The firmware is the same for both, since the GPIO drives either the driver input or the LED.
    - An OTM without the driver needs a 10k pull-up on GPIO18, so it doesn't read a fault.
    - How the driver detects an open lamp, and what `DIAG_EN`, `SEL` and `SEH` must be set to,
      comes from the TPS4H160B-Q1 datasheet. Not checked yet.
  - The left OTM uses GPIO13 / OUT3 and the right OTM uses GPIO12 / OUT2. Which output is used is a
    wiring choice (pairing.md, signals table).
  - **Firmware change:** `board_config.h` has the OTM lamp outputs on GPIO4 (running) and GPIO5
    (stop/turn), which are the feed sense pins on the PCB. Move them to GPIO11, 12 and 13, and split
    stop/turn into right and left.
  - Earlier this section put the lamp LED on GPIO5, from `board_config.h`.
- **ICM alert outputs (DECIDED 2026-12-13):** the breadboard ICM gets a buzzer, an LED and a button,
  so alerts beep, light and can be silenced on the ICM (system_plan item 17) as well as in the app.
  - Button: SW3 is GPIO40 per problem_definition.md and pairing.md.
  - **ICM inputs (decided 2026-12-13):**
    - Pins, from `docs/PCB schematics/In_Cab_Module.kicad_sch`: LH turn/stop on GPIO10, RH
      turn/stop on GPIO9, park on GPIO4. All three are ADC1, through the 56k/8.2k dividers.
    - **PCB change:** on the schematic, park (`Brown_ESP`) is wired to GPIO11. That is ADC2, which
      can't be read while the radio is on, and `vehicle_inputs` refuses it. Move it to GPIO4, which
      is unused.
    - **PCB change:** the divider note on the schematic says "ADC1 (GPIO4/5/6)". Change it to
      GPIO10/9/4.
    - **Firmware change:** `board_config.h` has left on 5, right on 3 and park on 4. Set left to
      10 and right to 9; park stays on 4.
    - Decision 1 earlier said GPIO5 / GPIO3, from `board_config.h`.
  - LED: red on GPIO21 (D3 on the ICM schematic), decided 2026-12-13. GPIO36 and GPIO41 were the
    other spare reds; GPIO35–37 are taken by octal PSRAM on the N16R8 dev modules.
  - Buzzer: GPIO18, per `docs/PCB schematics/In_Cab_Module.pdf`. On the PCB, Q1 (BSS138) switches
    the low side of LS1, an active 12 V piezo (CEP-2202AS), and R18 (100k) keeps it off during
    boot. LS1 is crossed out on the sheet because it is being replaced by a speaker (item 17). On the
    breadboard: an active buzzer switched the same way, so the firmware only turns GPIO18 on and off.

## Order

Agreed 2026-12-13.

0. **Foundation, built 2026-12-13** (compiles; not yet tested on hardware):
   - Bluetooth on for the ICM only (`sdkconfig.defaults.icm`).
   - BLE command queue and worker task, with reply helpers (`text_line.c`). Unknown commands get
     `ERR <CMD> UNKNOWN`.
   - Protocol 0x03: `signals` in `pair_info`, `feeds` in the status, the `BOOT_INFO` and `UNPAIR`
     message types, and a header-first version check (`comm_check_received`).
   - Pins in `board_config.h`, with the OTM's right and left stop/turn outputs split in
     `light_outputs`.
   - A lock on the ICM's peer list.
1. **The connect-sequence replies** (`VERSION`, `TIME`, `LIST`, `ALERTS`, `STATUS`). The app should
   connect and show "no lamps", which proves BLE end to end.
   - **Built 2026-12-13** (compiles; not yet tested on hardware). `ALERTS` replies `ALERTS 0` until
     step 4. `STATUS` lines show `-` for RSSI, feeds and firmware until the OTM reports them (steps 3
     and 4); faults are always `-` (lamp fault left out, decision 9). `STATUS ON` / `OFF` aren't
     handled yet: only the app's diagnostics screen sends them.
2. **The OTM's `main.c` (boot, light callback) and the ICM's light sender.** The OTM lamps follow
   the ICM's buttons.
   - **Built 2026-12-13** (compiles; not yet tested on hardware). ICM: `light_sender.c` sends
     `LIGHT_DATA` to each paired OTM on every input change and every 50 ms; saved lamps are added as
     peers at boot. OTM: loads its saved ICM at boot or starts pairing, drives the lamps from each
     light packet, and every init goes through `restart_if_failed`.
   - **Testable only after step 3:** the lamps follow the buttons only once an OTM is paired, and
     pairing is step 3.
3. **Pairing on both sides** (`FOUND`, `FLASH`, `LABEL`, `PAIR_RESP`/`PAIR_ACK`, `BOOT_INFO`), plus
   `REMOVE`/`UNPAIR` and the OTM's button for rehearsal resets.
   - **Built 2026-12-13** (compiles; not yet tested on hardware). ICM: `PAIR START` / `PAIR CANCEL`,
     `FOUND` once per lamp, `FLASH` / `FLASH STOP` (one lamp at a time), `LABEL` (pairing only: sends
     `PAIR_RESP` with the signals until the OTM answers `PAIR_ACK`, then saves), `DONE`, `REMOVE` /
     `REMOVE ALL` (sends `UNPAIR`), `PAIR ENDED TIMEOUT` after 10 min; stores each OTM's `BOOT_INFO`
     firmware version. OTM (`trailer_wireless.c`): saves the pairing from `PAIR_RESP`, stops the blink,
     sends `BOOT_INFO`; `UNPAIR` or a SW3 press forgets the ICM and goes back to pairing.
   - **Fixed:** if an OTM's `PAIR_ACK` is lost, it now answers the ICM's repeated `PAIR_RESP` instead of
     ignoring it (`trailer_wireless.c`); the ICM's found-lamp list can't overflow past 20.
   - **Not built:** `LOST`, `FAIL … NOT_SELECTED`, renaming with `LABEL` outside pairing, ending
     pairing when the phone disconnects. Tests: `docs/tests/pairing.md`.
4. **Status and link health, then alerts with the buzzer, LED and SW3.** Most alerts depend on the
   OTM's 1 s status reports.
   - **4a, status and link health: built 2026-12-13** (compiles; not yet tested on hardware). OTM
     (`otm_status.c`): feeds A/B and the supercap read every 10 ms (9 V / 6 V thresholds), a status
     report every 1 s and at once when a feed changes; with both feeds gone (POWER_LOST) it resends
     every 20 ms until the ICM's radio acknowledges one. ICM: a lamp is offline after 1 s without being
     heard (`CAB_PEER_TIMEOUT_TICKS` 3 s → 1 s; one failed send no longer counts); a check every
     100 ms sends `STATUS <MAC> …` to the app when a lamp's online state or feeds change; `STATUS ON` /
     `OFF` stream one line per lamp every 1 s. Tests: `docs/tests/status.md`.
   - **4b, alerts: built 2026-12-13** (compiles; not yet tested on hardware). `icm_alerts.c` keeps the
     alert list (identity = type + MAC + detail), the buzzer patterns, the LED and SW3; `cab_wireless.c`
     decides from the lamp check which alerts are active (`UNPLUGGED`, `LINK_LOST`, `LAMP_POWER_LOST`,
     `LAMP_SILENT`, `FEED_LOST`, `VERSION_MISMATCH`, `LAMPS_MISSING`) and answers `ALERTS` and `SILENCE`.
     Tests: `docs/tests/alerts.md`.
5. Rehearse with the phone connected. BLE and ESP-NOW share one radio, so watch for lamp lag.

The rest can be split at the team meeting: each item depends only on the foundation and the item
before it.

**Tests (2026-12-13):** each step comes with on-board tests (`pio test -e icm_test` / `otm_test`) and a
checklist in `docs/tests/`, to run on the dev modules now and again on the PCBs. Foundation and step 1:
`ble_connect.md`. Step 2: `light_path.md`. Every new board: `board_bringup.md`.

If pairing slips, a `DEMO_MODE`-only way to add the two OTMs by MAC would keep the demo alive.

## Where the docs and code disagree

- The app's `docs/HANDOFF.md` section 4 says the ICM has no Bluetooth yet. That is now partly out of
  date.
- [system_plan.md](system_plan.md) item 10 says light packets are broadcast. `cab_wireless_send`
  sends one packet to each OTM in turn. That's fine for two OTMs, but it differs from the doc.
- Chase's push also committed `compile_commands.json` (7,250 lines) and `.vscode/launch.json` to
  `main`.
