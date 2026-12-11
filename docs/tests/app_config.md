# Test: app_config (saved settings)

Must pass before `app_config` is merged into `main`.
Code: `src/app_config.c`, `include/app_config.h` · Tests: `test/test_app_config/test_main.c`

Checks that the ICM and OTM save, load and validate their settings correctly: lamps, keys, trailer
name, trip numbers and pairing, including that everything comes back after a reboot. The same test
file builds for each role, so it runs twice: once as the ICM, once as the OTM.

> **Warning:** these tests **erase everything app_config has saved** on the board (pairing, keys,
> name, trip number). Use a bench board, not a paired unit.

## Equipment

- ESP32-S3 dev board (`esp32-s3-devkitc-1`) and a USB data cable
- No wiring (jumpers from other suites can stay in place)

## Run

In a PlatformIO terminal in the repo folder:

```
pio test -e icm_test -f test_app_config
pio test -e otm_test -f test_app_config
```

`-f test_app_config` runs only this suite. Without it, each environment also runs its wired suite
(`test_vehicle_inputs` or `test_light_outputs`), which needs that suite's jumpers.

Expected:

- ICM: `21 Tests 0 Failures 0 Ignored`
- OTM: `16 Tests 0 Failures 0 Ignored`

## What the tests cover

"Reboot" below means `app_config_test_reload()`: the RAM copy is dropped and everything is loaded again
from flash, as after a power cycle. Every test after "before init" starts from an erased board.

### Both roles

| Test | Checks |
|---|---|
| `test_nvs_ready` | Flash storage started (needed by everything else) |
| `test_before_init_icm` / `test_before_init_otm` | Before init: reads are empty, saves are refused (`ESP_ERR_INVALID_STATE`) |
| `test_labels` | Lamp labels: 1–48 allowed characters (`A–Z a–z 0–9`, space, `- ' / &`); rejects empty, 49 characters, leading/trailing/double spaces, other characters, non-ASCII, NULL |
| `test_names` | Trailer names: same rules, 1–24 characters |
| `test_signals` | Allowed: `RUN`, `LEFT`, `RIGHT`, `RUN,LEFT`, `RUN,RIGHT`. Rejected: none, `LEFT,RIGHT`, `BACKUP`, unknown bits |
| `test_firmware_version` | Returns `FIRMWARE_VERSION`, in `YYYY.MM.DD` form |
| `test_serial` | Returns the chip's factory MAC (not all zeros) |
| `test_init_twice_ok` | Calling init again is harmless |

### ICM

| Test | Checks |
|---|---|
| `test_new_board_is_empty` | No lamps, no trailer key, trip 0 |
| `test_default_name` | `New Trailer XXXX` from the last two serial bytes |
| `test_add_find_get` | Added lamps can be found by MAC and listed by index, with every field intact |
| `test_add_rejects_bad_input` | Bad label, bad signals, NULL and an already-paired MAC are refused; nothing saved |
| `test_sixteen_lamps_max` | 16 lamps fit; the 17th is refused (`ESP_ERR_NO_MEM`) |
| `test_edit_lamp` | `LABEL` edit changes signals and label only (link key kept); unknown MAC and bad input refused without changes |
| `test_remove_lamp_frees_slot` | Removing a lamp frees its slot for a new one; removing it again is `ESP_ERR_NOT_FOUND` |
| `test_remove_all_keeps_trailer` | `REMOVE ALL` clears the lamps but keeps the trailer key and name |
| `test_key_pending` | Re-key marks every lamp; each lamp's confirmation clears only that lamp |
| `test_trailer_key` | Save and re-key the trailer key |
| `test_trailer_name` | Save a name; invalid names refused without changes |
| `test_trip_counter` | Trips count 1, 2, … |
| `test_survives_reboot_icm` | After a reboot: lamps (with key-pending flags), trailer key and name are back; the trip number continues from the saved one |

### OTM

| Test | Checks |
|---|---|
| `test_new_board_is_unpaired` | No ICM, keys or signals; a signal change is refused while unpaired |
| `test_save_pairing` | ICM MAC, link key, trailer key and signals all saved |
| `test_save_pairing_rejects_bad_input` | NULLs and an empty signal set refused; stays unpaired |
| `test_label_edit_changes_signals_only` | `set_signal_mask` changes the signals and keeps the keys; invalid signals refused |
| `test_rekey` | New trailer key saved; ICM and signals kept; refused while unpaired |
| `test_last_trip` | Saves newer trips, accepts the same trip, refuses an older one |
| `test_survives_reboot_otm` | After a reboot: pairing and last trip are back |
| `test_clear_pairing` | Forgetting the ICM clears everything, and it stays cleared after a reboot |

## If a test fails

- **`test_nvs_ready` fails:** the flash layout on the board is old. Flash any firmware from this repo
  over USB once (e.g. `pio run -e icm -t upload`), then run again.
- **Every test after "before init" fails with `ESP_ERR_INVALID_STATE`:** `app_config_init()` failed;
  the serial log shows why (`APP_CONFIG: ...`).
- **Upload fails:** hold BOOT, tap RESET, release BOOT, then run the command again.

## Results

| Date | Board | Tester | ICM (pass/fail) | OTM (pass/fail) | Notes |
|---|---|---|---|---|---|
| 2026-12-08 | ESP32-S3 dev board, 16 MB (COM4) | rhit-christdn | Pass (21/21) | Pass (16/16) | First run on hardware, new 8 MB flash layout. No wiring. |
