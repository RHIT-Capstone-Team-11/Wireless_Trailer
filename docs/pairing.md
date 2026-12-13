# Pairing Plan

How the ICM (in-cab module) and the OTMs (on-trailer modules) get paired, labelled and reconnected.
Status: plan, not implemented yet.

## Summary

- Pairing is done once per trailer, from a phone app connected to the ICM over Bluetooth (BLE).
- After that, the system reconnects automatically whenever the truck is on and the trailer is plugged in.
- The ICM travels with the trailer. When a trailer moves to another truck, the ICM moves with it and
  plugs into that truck's harness, so the OTMs never need re-pairing for a truck change.

## Initial pairing

1. **OTMs advertise.** An OTM that is not paired to any ICM is in pairing mode automatically. It
   repeatedly broadcasts its MAC address over ESP-NOW for any ICM to see.
2. **Phone pairs with the ICM.** The ICM's BLE is always on (see
   [system_plan.md item 3](system_plan.md#3-viewing-paired-otms)). The user presses the ICM's pairing
   button (SW3, GPIO40) to let a new phone bond to it; a bonded phone reconnects on its own after that.
   (Decided 2026-12-01: the button opens a 30 s window; up to 8 bonded phones; one phone connected at
   a time. Details: [app_protocol.md](app_protocol.md) section 4.)
3. **Pairing mode starts.** From the app, the user starts pairing; the ICM listens for OTM broadcasts.
4. **App lists OTMs.** The app shows every unpaired OTM the ICM can see.
5. **Identify.** When the user selects an OTM in the app, the ICM tells that OTM to flash its lamp, so
   the user can see which one on the trailer they just picked. All of the OTM's outputs blink
   together at 2 Hz until it's labeled or pairing ends. If it isn't labeled within **60 s**, the
   flashing stops and the app shows **"pairing failed: lamp not selected"**; the user can select it
   again to retry.
6. **Label.** The user names that OTM and picks which signals it follows (see [Labels](#labels)).
7. **Repeat** steps 5-6 for every OTM on the trailer.
8. **Finish.** The user turns pairing mode off from the app. The ICM sends each OTM its signal bits;
   each OTM saves them and the ICM's MAC in non-volatile memory (NVS). The ICM saves its list of
   OTMs, labels and signal bits in its own NVS. BLE stays on for alerts and the app.
   - **Updated 2026-12-01:** this saving now happens **per OTM at step 6**, as soon as the ICM replies
     `OK <MAC>` to its `LABEL`. Finishing (`DONE`) or cancelling (`PAIR CANCEL`) only ends pairing mode,
     so a dropped phone loses at most the OTM in progress.
   - Only one OTM blinks at a time: selecting another stops the first without a failure.

If the ICM loses contact with an OTM before that OTM's pairing completes, the ICM reports
"pairing failed" for that OTM and the user can retry it.

## Labels

Each OTM gets two things:

- **Label text:** a free-text name for the user, e.g. `front left running light`,
  `middle rear running light`, `left turn and brake light`. Maximum **48 characters**.
  Stored on the ICM (and shown in the app) only; the OTM doesn't need it.
- **Signals:** which truck signals the lamp follows. A lamp can follow more than one, because some
  lamps combine (e.g. a tail lamp that is dim for running and bright for left stop/turn).

| Signal | Name in commands | OTM output it drives |
|---|---|---|
| Running | `RUN` | Running output (OUT1) |
| Left stop/turn | `LEFT` | Left stop/turn output (OUT3) |
| Right stop/turn | `RIGHT` | Right stop/turn output (OUT2) |
| Backup | `BACKUP` | Backup output (OUT4) |

The OTM stores the signals as one bit each.

- **Two stop/turn outputs (decided 2026-12-13):** the OTM PCB has separate right and left stop/turn
  outputs, OUT2 and OUT3 (`docs/PCB schematics/On_Trailer_Module.kicad_sch`). Which one is used is a
  wiring choice: the installer wires the lamp to the output that matches its signals, and the OTM
  drives only the output its signals select. A cheaper driver with only two outputs may replace the
  TPS4H160 later, after the demo.

## App ↔ ICM commands (BLE)

Plain text, one command per message, so the app is simple to build and the ICM can be tested from a
generic BLE app (e.g. nRF Connect) before the real app exists. Two BLE characteristics on the ICM:
**Command** (app writes) and **Events** (ICM notifies).

> **The complete, current command set is in [app_protocol.md](app_protocol.md)** (UUIDs, every
> command and event, alerts, logs, firmware updates, and a binary **Data** characteristic for large
> transfers). It supersedes the table below where they differ, e.g. `FOUND` now includes signal
> strength, `FAIL` includes a reason, pairing has `PAIR START` / `PAIR CANCEL`, and `BACKUP` and
> `LEFT,RIGHT` are not accepted yet.

| Direction | Command | Meaning |
|---|---|---|
| ICM → app | `FOUND <MAC>` | An unpaired OTM is visible |
| ICM → app | `LOST <MAC>` | That OTM is no longer visible |
| app → ICM | `FLASH <MAC>` | Make that OTM flash its lamp |
| app → ICM | `LABEL <MAC> <SIGNALS> <label text>` | Name an OTM and set its signals |
| app → ICM | `DONE` | Finish pairing and save everything |
| ICM → app | `OK <MAC>` / `FAIL <MAC>` | Result for that OTM |
| ICM → app | `OK DONE` | Pairing finished |

- `<MAC>` is written `AA:BB:CC:DD:EE:FF`.
- `<SIGNALS>` is a comma list with no spaces, e.g. `RUN,LEFT`.
- `<label text>` is everything after the signals, so it can contain spaces.
- Example: `LABEL AA:BB:CC:DD:EE:FF RUN,LEFT left turn and brake light`

The longest `LABEL` message is about 100 bytes, more than BLE's default 20-byte message size. The ICM
requests a larger message size (MTU) when the phone connects; ESP32 and current phones support this.

## Normal operation (after pairing)

1. Truck on, trailer plugged in: the ICM and OTMs power up and load their pairing data from NVS.
2. The ICM broadcasts the current trailer status (left, right, running, backup) to its paired OTMs.
3. Each OTM only acts on packets from its stored ICM MAC, and turns on the outputs for its signals.
   Example: an OTM with `RUN,LEFT` turns on its running output when running is on and its stop/turn
   output when left is on.

## Changes this needs in the current code

To be confirmed before writing code:

- `include/comm_protocol.h`
  - Add a `backup` bit to `trailer_light_state_t` (one of the reserved bits).
  - ESP-NOW messages: OTM pairing broadcast with its MAC (could use the existing `COMM_MSG_PAIR_REQ`),
    flash command, signal-bits assignment, pairing finished.
- `include/app_config.h` / `src/app_config.c`
  - Replace the single `trailer_light_assignment_t` value with the signal bitmask.
  - Store the paired ICM MAC (OTM), and the OTM list with labels and signal bits (ICM).
  - **Built 2026-12-08** (storage only; see the header for the full API):
    - ICM: `app_config_add_lamp()` (pairing, at `LABEL`'s `OK`), `app_config_edit_lamp()` (`LABEL`
      outside pairing), `app_config_find_lamp()` / `app_config_get_lamp()` / `app_config_lamp_count()`,
      `app_config_remove_lamp()` / `app_config_remove_all_lamps()`, key-pending flags, trailer key, name
      and trip number.
    - OTM: `app_config_save_pairing()` (one write at `LABEL`'s `OK`), `app_config_set_signal_mask()`
      (`LABEL` edits; updates the saved pairing), ICM MAC, link key, trailer key, last trip,
      `app_config_clear_pairing()` (`REMOVE` or the pairing switch).
    - Validators shared with the Bluetooth module: `app_config_label_is_valid()`,
      `app_config_name_is_valid()`, `app_config_signals_are_valid()` (app_protocol.md 5.3, 5.4).
- ICM: BLE link to the app, always on, with bonding. ESP-NOW keeps running alongside it.
- `include/trailer_wireless.h`: OTM pairing mode when NVS has no ICM MAC; flash command handling.
- **Security at pairing (decided 2026-12-08, details in
  [system_plan.md item 25](system_plan.md#25-security)):**
  - The pairing broadcast and the ICM's reply each carry an ECDH public key and a nonce; both sides
    derive the lamp's ESP-NOW link key (LMK) from them and switch to encrypted one-to-one packets.
  - At `LABEL`'s `OK`, the ICM sends the trailer signing key, trip number and signal bits over that
    encrypted link.
  - `app_config` stores: ICM: per-lamp LMK and `key_pending` flag, trailer signing key; OTM: ICM MAC,
    LMK, trailer signing key, newest trip seen.

## Open questions

- **Replacing or moving an OTM:** how to clear an OTM's stored ICM (e.g. moving a working module to
  another trailer), and how to add one new OTM to an already paired trailer without redoing the rest.
  - **Resolved:** [system_plan.md](system_plan.md) items 2, 5 and 6 (Add a device, `REMOVE`, OTM
    pairing switch).
- **Missing OTM:** the app can't know how many OTMs a trailer should have unless the user tells it, so
  an OTM that never shows up (bad wiring, dead board) isn't flagged.
  - **Resolved:** the ICM knows its paired count (item 15) and raises `LAMPS_MISSING` when fewer
    check in after power-up ([app_protocol.md](app_protocol.md) section 8).
