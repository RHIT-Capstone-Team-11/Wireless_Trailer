# App ↔ ICM Protocol (Bluetooth LE)

How the phone app and the ICM (in-cab module) talk to each other: advertising, the Bluetooth service,
bonding, every command and event, the binary transfers for logs and firmware, and the alert list.

- **Status:** DECIDED 2026-12-01. Protocol version **1**.
- **Source of truth:** this file. `pairing.md` and `system_plan.md` describe *why* and *what*; this file
  is the exact wire format. Where they differ, this file wins and the difference should be fixed there.
- **Not implemented yet** in firmware. The app is built against a mock ICM that follows this file until
  the ICM side exists.
- Details filled in while drafting were confirmed on 2026-12-01; see
  [Confirmed details](#confirmed-details).

---

## 1. Overview

```
Phone app ── BLE (this file) ── ICM ── ESP-NOW ── OTMs (one per lamp)
```

- **One phone at a time.** The ICM accepts one BLE connection. While a phone is connected the ICM
  stops advertising, so other phones don't see it.
- **The ICM is the source of truth for lamps.** It stores every paired OTM, its label and its signals
  in NVS. The app reads them with `LIST` and never invents them.
- **Plain text commands** for everything except large files (logs, firmware), which use a separate
  binary characteristic. Text keeps the ICM testable from a generic BLE app (nRF Connect).
- In the app, an OTM is called a **lamp**. In this file "lamp" and "OTM" mean the same thing.

## 2. Advertising and identity

### Advertising packet (31 bytes, full)

| Field | AD type | Bytes | Contents |
|---|---|---|---|
| Flags | `0x01` | 3 | LE General Discoverable, BR/EDR not supported |
| Complete list of 128-bit service UUIDs | `0x07` | 18 | Service UUID (section 3) |
| Manufacturer specific data | `0xFF` | 10 | Company ID `0xFFFF` (sent little-endian: `FF FF`), then the 6-byte **factory base MAC**, most significant byte first (same order as printed `AA:BB:CC:DD:EE:FF`) |

- **Company ID `0xFFFF`** is the Bluetooth SIG's ID for testing and internal use. Replace it with a
  registered ID only if the product is ever certified and sold (one constant on each side).
- **Serial number = factory base MAC** (from eFuse). It never changes and is the same on every phone.
  This is how the app recognizes a specific ICM. Phone-side Bluetooth IDs are **not** used as identity
  (iPhone and web IDs differ per device).

### Scan response

| Field | AD type | Contents |
|---|---|---|
| Complete local name | `0x09` | The trailer name, 1–24 characters (section 5.3) |

- **Default name** before an admin names it: `New Trailer XXXX`, where `XXXX` is the last two MAC bytes
  in uppercase hex (e.g. `New Trailer 1A2B`).
- The name is set with `NAME` (section 6) and saved in NVS. A new name is advertised after the current
  phone disconnects.

### Advertising behavior

- Advertise only while no phone is connected. Stop on connect, resume on disconnect.
- Slow advertising interval while idle (system_plan item 3, ESP-NOW gets radio priority). Exact
  interval is a firmware tuning choice; the app scans for up to 10 s and must tolerate slow discovery.

## 3. GATT service

| Name | UUID | Properties | Security | Used for |
|---|---|---|---|---|
| **Service** | `09DE76EE-0E18-442B-93E7-FC6C8B2BFE32` | — | — | Advertised; app filters scans on it |
| **Command** | `08AFCD29-0A88-4728-9CD8-3B769B1642F9` | Write (with response) | Encrypted, bonded | App → ICM text commands |
| **Events** | `0867A3A6-BEC8-4935-8607-CCB576F796C5` | Notify | Encrypted, bonded | ICM → app text replies and events |
| **Data** | `DAEC31BE-FB00-49FC-8CF8-7CF73A21BD12` | Write without response, Notify | Encrypted, bonded | Binary transfers: firmware (app → ICM), logs (ICM → app) |

- **MTU:** the ICM accepts an ATT MTU up to 517. The app requests a larger MTU right after
  connecting (Android must ask; iOS negotiates on its own, usually 185 or more). Text messages need
  an MTU of at least **131** (128 + 3). Data packets use the full negotiated size.
- The app must **subscribe to Events** before sending any command, and subscribe to Data before a log
  download.
- Write without response is not supported on Command; every command uses write with response.

## 4. Bonding

| Rule | Value |
|---|---|
| Method | LE Secure Connections, "Just Works" (the ICM has no screen or keypad). The phone shows its normal system prompt, e.g. "Pair with Trailer 3?" |
| Opening the window | Press **SW3** (GPIO40). The ICM accepts new bonds for **30 seconds** |
| Outside the window | New pairing requests are rejected. Already-bonded phones connect normally at any time |
| Bonded phones stored | Up to **8**, in NVS. A 9th phone replaces the **least recently used** one |
| Characteristics | Command, Events and Data all require an encrypted, bonded link. Reading/subscribing without one fails, which is what triggers the system prompt on iOS |

- **SW3 is shared with alerts** (system_plan item 17): a press while an alert is sounding silences it;
  otherwise it opens the bonding window. The app's instructions say "Press the button on the ICM. If an
  alarm is sounding, press it again after the alarm stops."
- **Roles are not enforced by the ICM.** The app limits what drivers can do (admins vs drivers), but
  the ICM accepts every command from any bonded phone. Physical access to SW3 is the real gate.

## 5. Message rules

### 5.1 Framing

- **One message per BLE write or notification.** No line ending, no length prefix.
- **Maximum 128 bytes** per text message.
- **ASCII only.** Keywords are UPPERCASE. Fields are separated by **one space**.
- Free text (a label or name) is always the **last field**, so it may contain spaces.
- `-` means "none" or "not applicable" in any field.
- Numbers are decimal. Negative numbers have a leading `-` (e.g. RSSI `-62`).
- MACs are written `AA:BB:CC:DD:EE:FF` (uppercase hex, colons).

### 5.2 Requests, replies and events

- The app sends **one command at a time** and waits for its reply before sending the next.
- **Replies** start with `OK`, `FAIL`, `ERR`, or the command's own keyword (`VERSION`, `LIST`,
  `ALERTS`, `STATUS`, `LOG`).
  - `OK ...` – the command worked.
  - `FAIL <MAC|-> <REASON>` – the command was valid but couldn't be done for that lamp (section 9).
  - `ERR <COMMAND> <REASON>` – the command itself was unknown, malformed or not allowed right now
    (section 9).
- **Events** can arrive at any time, including between a command and its reply. The app routes them by
  their first keyword (`FOUND`, `LOST`, `ALERT`, `CLEAR`, `SILENCED`, `STATUS`, `PAIR`, `UPDATE`,
  `FAIL ... NOT_SELECTED`).
- **Reply timeouts** (app side): 5 s for most commands, longer where noted in section 6. On a timeout
  the app treats the command as failed and may retry once.

### 5.3 Text fields

| Field | Allowed characters | Length |
|---|---|---|
| Lamp label | `A–Z a–z 0–9`, space, `- ' / &` | 1–48 |
| Trailer name | Same as label | 1–24 |

No leading or trailing spaces and no double spaces. The app filters input as the user types; the ICM
rejects anything else with `FAIL <MAC> BAD_LABEL` or `ERR NAME BAD_FORMAT`.

### 5.4 Signals

`<SIGNALS>` is a comma list with no spaces, in this order: `RUN`, `LEFT`, `RIGHT`, `BACKUP`.

| Signal | Lamp output | Allowed now |
|---|---|---|
| `RUN` | Running (OUT1) | Yes |
| `LEFT` | Left stop/turn (OUT3) | Yes |
| `RIGHT` | Right stop/turn (OUT2) | Yes |
| `BACKUP` | Backup (OUT4) | **No** – input not wired yet (item 20). Rejected with `BAD_SIGNALS`. The app shows it greyed out with "Not implemented yet" |

- At least one signal is required.
- **`LEFT` and `RIGHT` together are not allowed.** One OTM drives one lamp, wired to one stop/turn
  output (OUT2 or OUT3; see [pairing.md](pairing.md)). Rejected with `BAD_SIGNALS`.
- Valid today: `RUN`, `LEFT`, `RIGHT`, `RUN,LEFT`, `RUN,RIGHT`.

### 5.5 Versions

- **Firmware version:** date based, `YYYY.MM.DD`, with an optional `.N` for a second build on the same
  day (e.g. `2026.12.01`, `2026.12.01.2`). For people; the app only displays it.
- **Protocol version:** a whole number, currently `1`. It changes only when this file changes in a way
  that breaks the other side. The app compares it on every connect (section 7).

## 6. Commands

"Who" is what the **app** allows (section 4: the ICM doesn't check roles). "Auto" means the app sends it
on its own, whatever the user's role.

### Session

| Command | Reply | Who | Notes |
|---|---|---|---|
| `VERSION` | `VERSION <firmware> <protocol> <serial>` | Auto | e.g. `VERSION 2026.12.01 1 AA:BB:CC:DD:EE:FF`. Sent once per connection. Serial lets every platform confirm which ICM it reached, including web, where the advertisement isn't readable before connecting |
| `TIME <utc_seconds>` | `OK TIME <trip> <uptime_s>` | Auto | Once per connection. Phone's UTC time in seconds since 1970. The ICM replies with its current trip number and seconds since power-on, so the app can map that trip to real time |
| `NAME <name>` | `OK NAME` / `ERR NAME BAD_FORMAT` | Auto | Sent when the cloud name differs from the advertised one (cloud wins). Saved in NVS, advertised after disconnect |

### Lamps

| Command | Reply | Who | Notes |
|---|---|---|---|
| `LIST` | `LIST <n>`, then n × `PAIRED <MAC> <SIGNALS> <ONLINE\|OFFLINE> <label>` | Auto | Count first. `LIST 0` = no lamps |
| `REMOVE <MAC>` | `OK <MAC>` or `OK <MAC> NOT_REACHED` / `FAIL <MAC> UNKNOWN_MAC` | Admin | `OK <MAC>`: removed and the lamp was told to forget the ICM (back in pairing mode). `NOT_REACHED`: removed from the ICM only; the lamp needs its pairing button pressed before reuse. Timeout 10 s |
| `REMOVE ALL` | Per lamp `OK <MAC>` or `OK <MAC> NOT_REACHED`, then `OK ALL` | Admin | Item 7. The app asks the user to type to confirm first. Timeout 10 s per lamp |
| `LABEL <MAC> <SIGNALS> <label>` | `OK <MAC>` / `FAIL <MAC> <REASON>` | Admin | Outside pairing: edits a paired lamp (item 4). During pairing: pairs a found lamp (section 6, Pairing). Timeout 15 s |
| `FLASH <MAC>` | `OK FLASH <MAC>` / `FAIL <MAC> UNKNOWN_MAC` / `FAIL <MAC> NOT_REACHED` | Admin | Outside pairing: blinks a **set-up** lamp so it can be found on the trailer. **The lamp ignores the truck's signals while blinking**, so the app first asks "Is the truck parked?". Ends on `FLASH STOP`, after 60 s, or on disconnect. No `NOT_SELECTED` outside pairing |
| `FLASH STOP` | `OK FLASH STOP` | Admin | Stops any blink, in or out of pairing. The app shows a Stop button while a lamp blinks |

### Pairing (adding lamps)

| Command | Reply | Who | Notes |
|---|---|---|---|
| `PAIR START` | `OK PAIR` / `ERR PAIR NOT_NOW` | Admin | ICM listens for unpaired lamps and sends `FOUND` / `LOST`. `NOT_NOW` if already pairing or updating |
| `FLASH <MAC>` | `OK FLASH <MAC>` / `FAIL <MAC> <REASON>` | Admin | Makes that lamp blink all outputs at 2 Hz. Only one lamp blinks at a time: a new `FLASH` silently stops the previous one (no `FAIL` for it). Also works outside pairing (Lamps table above) |
| `LABEL <MAC> <SIGNALS> <label>` | `OK <MAC>` / `FAIL <MAC> <REASON>` | Admin | **The lamp is saved at this `OK`** (ICM NVS, and the lamp saves its signals and the ICM's MAC). The blinking stops |
| `DONE` | `OK DONE` | Admin | Ends pairing mode. Lamps already saved stay saved |
| `PAIR CANCEL` | `OK CANCEL` | Admin | Ends pairing mode. Only the lamp in progress (blinking, not yet labeled) is dropped |

Pairing also ends on its own when the phone disconnects, or after **10 minutes** with no pairing
command (item 8). If the phone is still connected, the ICM sends `PAIR ENDED TIMEOUT`.

### Alerts

| Command | Reply | Who | Notes |
|---|---|---|---|
| `ALERTS` | `ALERTS <n>`, then n × `ALERT ...` lines (section 8) | Auto | Every active alert. Sent on connect so a phone that connects late still sees everything |
| `SILENCE <TYPE> <MAC\|-> <DETAIL\|->` | `OK SILENCE` / `ERR SILENCE NOT_FOUND` | Driver + admin | Silences **one** alert. The ICM owns the timing: critical alerts come back after the silence period (item 23). The LED stays on until the fault clears |

### Status

| Command | Reply | Who | Notes |
|---|---|---|---|
| `STATUS` | `STATUS <n>`, then n × `STATUS <MAC> ...` lines | Auto | Every paired lamp |
| `STATUS ON` | `OK STATUS` | Auto | Stream: one `STATUS` line per paired lamp every **1 s**. The app turns it on only while the diagnostics screen is open |
| `STATUS OFF` | `OK STATUS` | Auto | Stops the stream. Also stops on disconnect |

### Logs

| Command | Reply | Who | Notes |
|---|---|---|---|
| `LOG <MAC> FROM <record>` | `LOG <MAC> <count> <bytes> <first_record>`, then Data packets, then `LOG END <MAC> <last_record> <crc32>` / `FAIL <MAC> NOT_REACHED` / `FAIL <MAC> UNKNOWN_MAC` | Driver + admin | Section 10. `FROM 0` = everything still stored. If `first_record` is higher than asked, the oldest records were overwritten (the log wraps) |
| `LOG CANCEL` | `OK CANCEL` | Driver + admin | Stops a download |

### Firmware update

| Command | Reply | Who | Notes |
|---|---|---|---|
| `UPDATE START <ICM\|OTM> <size> <sha256> <version>` | `OK UPDATE <bytes_have>` / `ERR UPDATE NOT_NOW` / `FAIL - TOO_BIG` | Admin | Section 11. `bytes_have` > 0 means a previous transfer of the same file can resume from there |
| `UPDATE STATUS` | `OK UPDATE <bytes_have>` | Admin | Bytes received in order so far. The app asks every 32 KB and resumes from this number |
| `UPDATE FINISH` | `OK VERIFIED` / `FAIL - BAD_CHECKSUM` | Admin | ICM checks the SHA-256 of the whole file |
| `UPDATE INSTALL` | `OK INSTALL`, then `UPDATE ...` events | Admin | OTM file: relays to every paired lamp. ICM file: installs on itself and reboots |
| `UPDATE RETRY` | `OK INSTALL`, then `UPDATE ...` events | Admin | Re-sends the OTM file to lamps that failed |
| `UPDATE CANCEL` | `OK CANCEL` | Admin | Before `UPDATE INSTALL` only |

## 7. Connection sequence

Every time the app connects:

1. Connect, request MTU (Android), bond if needed, discover the service, subscribe to Events.
2. `VERSION`
   - Protocol **lower** than the app's → show "This ICM needs a firmware update." Only `VERSION` and
     the update flow are allowed.
   - Protocol **higher** than the app's → show "Update the Wire[Less] app to use this trailer." Stop.
   - Serial doesn't match the trailer the app meant to reach → disconnect and show an error.
3. `TIME <utc_seconds>` → record `(trailer, trip, uptime_s, utc)` so trip times can be shown as dates.
4. `NAME <name>` if the cloud name differs from the advertised name.
5. `LIST` → upload the lamp-list snapshot to the cloud.
6. `ALERTS` → show active alerts; record them in alert history.
7. `STATUS` → fill the live status.

After that, events arrive as they happen.

## 8. Events

| Event | When |
|---|---|
| `FOUND <MAC> <RSSI>` | During pairing, an unpaired lamp is first seen. RSSI in dBm (app lists strongest first) |
| `LOST <MAC>` | During pairing, that lamp hasn't been seen for about **5 s**, or it paired with another ICM (item 9) |
| `FAIL <MAC> NOT_SELECTED` | The blinking lamp wasn't labeled within **60 s**. App shows "Lamp not selected. Tap it to try again." |
| `PAIR ENDED TIMEOUT` | Pairing ended after 10 minutes with no activity |
| `ALERT <LEVEL> <TYPE> <MAC\|-> <DETAIL\|-> <AGE_S> <SOUND>` | An alert starts, changes level, or starts sounding again |
| `CLEAR <TYPE> <MAC\|-> <DETAIL\|->` | That alert's fault is gone |
| `SILENCED <TYPE> <MAC\|-> <DETAIL\|->` | That alert was silenced (from the app or the ICM button) |
| `STATUS <MAC> ...` | A lamp's ONLINE/OFFLINE, feeds or faults changed, or every 1 s while `STATUS ON` |
| `UPDATE PROGRESS <MAC> <PCT>` | Firmware relay progress for one lamp |
| `UPDATE DONE <MAC> OK` / `UPDATE DONE <MAC> FAIL <REASON>` | One lamp finished (after up to 3 automatic retries) |
| `UPDATE SUMMARY <ok> <failed>` | Relay to all lamps finished |
| `UPDATE REBOOTING` | The ICM is installing its own update and will disconnect |

### 8.1 Alert lines

```
ALERT <LEVEL> <TYPE> <MAC|-> <DETAIL|-> <AGE_S> <SOUND>
ALERT WARNING LAMP_FAULT AA:BB:CC:DD:EE:FF STOP_TURN 42 ON
ALERT WARNING LAMPS_MISSING - 6/8 12 ON
```

- One alert is identified by **TYPE + MAC + DETAIL**. A new `ALERT` line with the same identity
  replaces the old one (e.g. `LAMP_SILENT` moving from `INFO` to `WARNING`).
- `AGE_S`: seconds since the alert started.
- `SOUND`: `ON` (sounding), `SILENCED` (silenced, fault still present), `NONE` (this level never
  sounds). The app shows the Silence button only for `ON`.

### 8.2 Alert catalogue

| Level | Type | MAC | Detail | Starts when | Clears when | Item |
|---|---|---|---|---|---|---|
| CRITICAL | `VERSION_MISMATCH` | lamp | `-` | A lamp reports a different protocol version | Versions match | 23 |
| URGENT | `UNPLUGGED` | `-` | `-` | Every lamp still heard reports `POWER_LOST` within about 2 s of each other (trailer lost truck power). One trailer-wide alert, not one per lamp. The 2 s is firmware-tunable | Lamps are back online | 12 |
| URGENT | `LAMP_POWER_LOST` | lamp | `-` | **One** lamp reports `POWER_LOST` (both its feeds gone) while other lamps still have power; usually that lamp's wiring | That lamp has power again | 12 |
| URGENT | `LINK_LOST` | `-` | `-` | No lamp is responding (whole link lost). One trailer-wide alert | Any lamp responds again | 11 |
| WARNING | `FEED_LOST` | lamp | `A` / `B` | One 12 V feed missing | Feed back | 13 |
| WARNING | `LAMP_FAULT` | lamp | `RUN` / `STOP_TURN` / `BACKUP` | Lamp driver reports a fault on that output | Fault gone | 14 |
| INFO → WARNING | `LAMP_SILENT` | lamp | `-` | **INFO** after 1 s with no ack from one lamp while others work (LED only). **WARNING** at 3 s (beep + phone). Not raised for a lamp under an active `LAMP_POWER_LOST` or `UNPLUGGED` | Lamp reports again | 15 |
| WARNING | `LAMPS_MISSING` | `-` | `<found>/<expected>` | After power-up, fewer paired lamps have checked in than are paired. Checked **10 s** after power-up | All paired lamps checked in | 15 |

Phone notifications (app side): CRITICAL, URGENT and WARNING notify; users can mute WARNING; CRITICAL
and URGENT can't be muted; INFO is in-app only.

### 8.3 Status lines

```
STATUS <MAC> <ONLINE|OFFLINE> <RSSI> <FEEDS> <FAULTS> <CAP_MV> <FW> <AGE_S>
STATUS AA:BB:CC:DD:EE:FF ONLINE -62 AB - 4870 2026.12.01 0
STATUS 11:22:33:44:55:66 OFFLINE -81 A STOP_TURN 4210 2026.12.01 37
```

| Field | Values |
|---|---|
| `RSSI` | Signal strength of that lamp's last packet, measured at the ICM, dBm. `-` if never heard |
| `FEEDS` | `AB`, `A`, `B` or `-`: which 12 V feeds are present |
| `FAULTS` | Comma list of `RUN`, `STOP_TURN`, `BACKUP`, or `-` |
| `CAP_MV` | Supercap voltage in mV |
| `FW` | That lamp's firmware version, or `-` if unknown |
| `AGE_S` | Seconds since the ICM last heard from that lamp |

## 9. Failure and error reasons

### `FAIL <MAC|-> <REASON>`

| Reason | Meaning | App text (suggested) |
|---|---|---|
| `NOT_SELECTED` | Blinking lamp wasn't labeled within 60 s | "Lamp not selected. Tap it to try again." |
| `NOT_REACHED` | The lamp stopped answering over ESP-NOW | "Couldn't reach this lamp. Check its power and try again." |
| `FULL` | Already 16 lamps on this ICM | "This trailer already has 16 lamps." |
| `UNKNOWN_MAC` | No found or paired lamp with that MAC | "This lamp is no longer nearby." |
| `BAD_SIGNALS` | No signals, `LEFT,RIGHT`, or `BACKUP` | (App prevents this) |
| `BAD_LABEL` | Label empty, too long, or a character not allowed | (App prevents this) |
| `TOO_BIG` | Firmware file larger than the update slot | "This firmware file is too large." |
| `BAD_CHECKSUM` | SHA-256 of the received file doesn't match | "The download was damaged. Try again." |

### `ERR <COMMAND> <REASON>`

| Reason | Meaning |
|---|---|
| `UNKNOWN` | Command not recognized |
| `BAD_FORMAT` | Wrong number or kind of fields, or bad text |
| `TOO_LONG` | Over 128 bytes |
| `NOT_NOW` | Not allowed in the current state: `DONE`/`PAIR CANCEL` outside pairing, `PAIR START` while pairing or updating, most commands during an update (section 11.2) |
| `NOT_FOUND` | `SILENCE` for an alert that isn't active |

## 10. Log download

Logs live on each lamp (OTM) in a 1–2 MB wrap-around log partition (item 24). The ICM fetches the
requested records from the lamp over ESP-NOW and passes them to the phone on the **Data**
characteristic.

### 10.1 Flow

1. App: `LOG <MAC> FROM <record>` (the first record it doesn't have yet; the cloud remembers the last
   record downloaded per lamp).
2. ICM: `LOG <MAC> <count> <bytes> <first_record>`.
3. ICM: Data notifications (10.2) until all bytes are sent.
4. ICM: `LOG END <MAC> <last_record> <crc32>`. CRC-32 (IEEE 802.3, as in zlib) over all record bytes,
   8 hex digits.
5. App checks the CRC. On a gap (missing offset) or bad CRC, it asks again with `FROM` = the record
   after the last complete one.

### 10.2 Data packet format

Little-endian.

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | Stream type: `0x01` = log, `0x02` = firmware |
| 1 | 4 | Byte offset of this payload from the start of the transfer |
| 5 | rest | Payload (up to MTU − 3 − 5 bytes) |

Notifications aren't acknowledged, so the app detects a missing packet by a jump in the offset.

### 10.3 Record format (16 bytes, little-endian)

Every record is 16 bytes and numbered, which is what makes "new since last download" and resuming work.

| Bytes | Field | Event record | Status record (every 10 s) |
|---|---|---|---|
| 0 | Type | `0x01` | `0x02` |
| 1–4 | Record number | uint32, increases by 1 per record | same |
| 5–6 | Trip number | uint16. `0` = time unknown | same |
| 7–10 | Seconds since ICM power-on | uint32 | same |
| 11 | | Event code (below) | Flags: bit0 feed A present, bit1 feed B present, bit2 fault RUN, bit3 fault STOP_TURN, bit4 fault BACKUP |
| 12 | | Event detail | Supercap mV, low byte |
| 13 | | Reserved, 0 | Supercap mV, high byte |
| 14 | | Reserved, 0 | RSSI of ICM packets at the lamp, int8 dBm |
| 15 | | Reserved, 0 | Reserved, 0 |

**Event codes (firmware may add more later):**

| Code | Event | Detail |
|---|---|---|
| `0x01` | Lamp fault set | Output: 0 RUN, 1 STOP_TURN, 2 BACKUP |
| `0x02` | Lamp fault cleared | Output |
| `0x03` | Feed lost | 0 A, 1 B |
| `0x04` | Feed restored | 0 A, 1 B |
| `0x05` | Power lost (`POWER_LOST` sent) | 0 |
| `0x06` | Link lost | 0 |
| `0x07` | Link restored | 0 |
| `0x08` | Lamp started (boot) | 0 |
| `0x09` | Time received from ICM | 0 |

### 10.4 Time on the lamps

Lamps have no clock. Timestamps are **trip number + seconds since ICM power-on**:

- The ICM keeps a **trip counter** in NVS (+1 at each power-up, starting at 1).
- At startup the ICM broadcasts the trip number and its seconds since power-on once. Each lamp counts on
  its own after that.
- **Catch-up:** a lamp that missed it (out of range, powered up late, rebooted) sets a "need time" flag
  in its status report; the ICM then sends the time to that lamp directly.
- Until it has the time, a lamp writes trip `0` (unknown).
- Light packets are **not** changed.
- The app turns trip time into real time using the `TIME` reply from any phone connected during that
  trip. Trips with no phone connected show as "Trip 41, 12 min after start".

## 11. Firmware update

Item 22. Each release has two files: an **ICM** build and an **OTM** build. Admins upload releases to the
company cloud; phones download them and offer "Update available" when connected to an older ICM.

### 11.1 Order

1. Confirm with the user that the truck is parked (the ICM doesn't check).
2. **OTM file first:** `UPDATE START OTM ...`, send Data, `UPDATE FINISH`, `UPDATE INSTALL`.
   - The ICM relays it to every paired lamp over ESP-NOW (`UPDATE PROGRESS`, `UPDATE DONE`).
   - Each lamp verifies, switches slot, reboots, and rolls back if the new firmware doesn't start.
   - The ICM retries each failed lamp **3 times**, then sends `UPDATE SUMMARY`.
   - If any lamp failed, the app lists those lamps with **Retry failed lamps** (`UPDATE RETRY`).
     **The ICM file is not installed until every lamp has updated**, so versions stay matched.
3. **ICM file last:** `UPDATE START ICM ...`, send Data, `UPDATE FINISH`, `UPDATE INSTALL` →
   `UPDATE REBOOTING`. The ICM switches slot and reboots (with rollback if it doesn't start). The app
   reconnects and checks `VERSION`.

### 11.2 Transfer

- Data packets with stream type `0x02`, written without response, offset in the header.
- The app sends at a steady pace and calls `UPDATE STATUS` every 32 KB; if `bytes_have` is behind, it
  resends from there.
- After a dropped connection, `UPDATE START` with the same file returns `bytes_have` > 0 and the app
  continues from there.
- **Integrity:** SHA-256 over the whole file, checked at `UPDATE FINISH`. **Signing** is planned later;
  the format leaves room for it (a signature field can be appended to `UPDATE START` in a later
  protocol version).
- While an update is in progress the ICM answers `ERR <COMMAND> NOT_NOW` to everything except
  `VERSION`, `ALERTS`, `SILENCE`, `STATUS` and `UPDATE ...`, so the app can still show and silence
  alerts. Log downloads, lamp setup and `FLASH` wait, since they would compete for radio time.

## 12. Limits

| Limit | Value | Source |
|---|---|---|
| Lamps per ICM | 16 | Item 25 (ESP-NOW encrypted peers) |
| Bonded phones per ICM | 8, least recently used replaced | Decision 2026-12-01 |
| Phones connected at once | 1 | Decision 2026-12-01 |
| Bonding window after SW3 | 30 s | Decision 2026-12-01 |
| Identify blink | 2 Hz, 60 s timeout (in and out of pairing) | `pairing.md`, `board_config.h` |
| Pairing inactivity timeout | 10 min | Item 8 |
| Text message | 128 bytes | Section 5 |
| Lamp label | 48 characters | `pairing.md` |
| Trailer name | 24 characters | Section 2 |
| Status stream | 1 per lamp per second | Section 6 |
| Firmware update retries per lamp | 3 | Section 11 |

## 13. Example sessions

`→` app to ICM, `←` ICM to app.

### First connection and adding two lamps

```
(user presses SW3, app connects, phone shows "Pair with New Trailer 1A2B?", user taps Pair)
→ VERSION
← VERSION 2026.12.01 1 AA:BB:CC:DD:1A:2B
→ TIME 1796140800
← OK TIME 41 95
→ NAME Trailer 3
← OK NAME
→ LIST
← LIST 0
→ ALERTS
← ALERTS 0
→ PAIR START
← OK PAIR
← FOUND 11:22:33:44:55:01 -48
← FOUND 11:22:33:44:55:02 -52
← FOUND 66:77:88:99:AA:01 -88
→ FLASH 11:22:33:44:55:01
← OK FLASH 11:22:33:44:55:01
→ LABEL 11:22:33:44:55:01 RUN,LEFT left tail light
← OK 11:22:33:44:55:01
→ FLASH 11:22:33:44:55:02
← OK FLASH 11:22:33:44:55:02
(user waits too long)
← FAIL 11:22:33:44:55:02 NOT_SELECTED
→ FLASH 11:22:33:44:55:02
← OK FLASH 11:22:33:44:55:02
→ LABEL 11:22:33:44:55:02 RUN,RIGHT right tail light
← OK 11:22:33:44:55:02
← LOST 66:77:88:99:AA:01
→ DONE
← OK DONE
```

### An alert while driving

```
← ALERT WARNING LAMP_FAULT 11:22:33:44:55:01 STOP_TURN 0 ON
← STATUS 11:22:33:44:55:01 ONLINE -55 AB STOP_TURN 4900 2026.12.01 0
→ SILENCE LAMP_FAULT 11:22:33:44:55:01 STOP_TURN
← OK SILENCE
← SILENCED LAMP_FAULT 11:22:33:44:55:01 STOP_TURN
(bulb replaced later)
← CLEAR LAMP_FAULT 11:22:33:44:55:01 STOP_TURN
```

### Log download

```
→ LOG 11:22:33:44:55:01 FROM 5021
← LOG 11:22:33:44:55:01 812 12992 5021
(Data notifications: 01 | offset | records ...)
← LOG END 11:22:33:44:55:01 5832 9A3F12C4
```

## 14. Testing without the app

Every text command can be sent from **nRF Connect** (Android/iOS): connect, bond, subscribe to Events,
write the command as UTF-8 text to Command. Binary transfers need the app or a script.

## Confirmed details

Filled in while drafting and confirmed 2026-12-01:

1. `VERSION` returns the serial: `VERSION <firmware> <protocol> <serial>`. Sent once per connection.
2. `TIME` replies `OK TIME <trip> <uptime_s>`.
3. `FLASH` also works on set-up lamps outside pairing, with a parked prompt in the app, `FLASH STOP`,
   and the same 60 s limit.
4. `LOST` after about 5 s unseen.
5. `UNPLUGGED` and `LINK_LOST` are single trailer-wide alerts. A single lamp losing power is
   `LAMP_POWER_LOST` (urgent); a single silent lamp is `LAMP_SILENT` (item 15).
6. `LAMPS_MISSING` is checked 10 s after ICM power-up.
7. `SOUND` field on alert lines (`ON` / `SILENCED` / `NONE`).
8. Log event codes as listed in section 10.3.
9. During an update: `VERSION`, `ALERTS`, `SILENCE`, `STATUS` and `UPDATE ...` only.
10. Drivers and admins can both download logs.
11. `PAIRED` lines use uppercase `ONLINE` / `OFFLINE`.

## Change history

| Date | Protocol | Change |
|---|---|---|
| 2026-12-01 | 1 | First version |
