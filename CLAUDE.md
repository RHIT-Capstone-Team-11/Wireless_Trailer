@AGENTS.md

# Session handoff (2026-11-30)

Context carried over from a claude.ai session. Where this disagrees with `docs/`, point it out; the docs are the source of truth.

## Project
- Rose-Hulman ECE 460/461/462 capstone, Team 11. Client: Professional Cemetery Services.
- Fleet: 2015–2026 F-450s. Test truck: 2018 F-150 3.5L.
- ICM (in-cab module) taps the truck's trailer lamp signals and sends them over ESP-NOW to OTMs (on-trailer modules), one OTM per lamp.
- 12 V, ground and brake stay hardwired and redundant.
- Each OTM has a supercap so it can report power loss.
- The LiPo in the OTM schematic is for later. It is not used now.

## Truck tap (2018 F-150)
- TRM = Trailer Module, at the left end of the dash. Tap connector C2498C:
  - Pin 1, YEL (CAT06): LH turn/stop
  - Pin 8, GRN (CAT09): RH turn/stop
  - Pin 12, BRN (CAT11): park
  - Pin 3, ORG (CAT14): VBATT trailer charge output, goes to 7-pin pin 5
  - Pins 2 and 4–7: Pro Trailer Backup Assist knob. Pin 2 is NOT the brake.
- BCM relays in the BJB drive the lamp lines. The TRM only monitors them.
- Brake comes from the TBM (C263 pin 14, BLU CAT19) to 7-pin pin 3. It does not come from the TRM.
- Backup is not on the TRM. It comes from the Trailer Tow Backup Lamp Relay in the BJB (Fuse 74 10 A, GRY/BRN to 7-pin pin 7). Backup is deferred and not tapped for now.
- Ground comes from a factory ground bolt under the dash, not from the TRM.
- The charge line (CAT14) seems to be live only when the TRM detects a trailer. This is untested.

## Interposer / ICM harness
- Solder-seal Y-splices into the TRM lines.
- 12 V branch: 3 A inline mini blade fuse (VANSIHO 18 AWG, IP65). No fuse on ground.
- Branch wire: 20–22 AWG.
- ICM J2: Molex Micro-Fit 43045-0600 header.
  - Mating plug: 43025-0600 housing with 43030-0007 terminals (20–24 AWG).
  - Crimper: IWISS IWS-3220M or Molex 63819-0900. Check the parts room first.

| J2 pin | Signal | Wire   |
|--------|--------|--------|
| 1      | VBATT  | orange |
| 2      | GND    | white  |
| 3      | RH     | green  |
| 4      | Park   | brown  |
| 5      | LH     | yellow |
| 6      | Backup | empty  |

- Firmware: keep the backup input in the code but read it as off.
- Bench test: 10k/2.2k dividers into analogRead, ESP powered over USB, common ground.

## Trailer cable
- Del City 97771DL:
  - 6 × 12 AWG + 1 × 10 AWG
  - 15.2 mm OD
  - GPT per SAE J1128, PVC jacket rated 80 °C
  - $3.07/ft
- It has three grounds. They are combined at the OTM input.
- The 10 AWG ground needs a WAGO 221-615. The 221-415 only takes up to 12 AWG.
- The M25 gland seals 13–18 mm cable.
- Rejected options:
  - 12/7 SOOW: 18.9 mm, too big for the gland, $4.54/ft.
  - GAALFLEX 32230H70071A12: 15.8 mm, $4.19/ft.
- Decision doc: https://claude.ai/artifact/NrVJQJ7bEVdXFmuHunZLMw

## OTM schematic (Draft1_1) open items
- U3 LMR36006FSC3RNXTQ1 is the fixed 3.3 V part. The 5.31 V divider needs the adjustable LMR36006FSCQRNXTQ1.
- D14 is on 12V_TRM.
- F1/F2 1812L110 is marginal.
- R29 is rated 0.25 W.
- The SMBJ24A doesn't line up with the PTC's 33 V rating.
- Supercap PHV-5R4V155-R (1.5 F, 5.4 V):
  - Takes about 4 min to become useful.
  - About 60% of its energy is unusable.
  - Boost + HV0810 is smaller: about 107 vs 156 mm², and 13.5 vs 22 mm tall.

## Housings
- **OTM v9:** 160 × 100 mm footprint, 72.6 mm tall. Glands bring it to about 187 mm end to end.
  - Queued for v10 (build only on go-ahead):
    - Open the rail undersides.
    - Remove the cap hole and the antenna slot.
    - Two WAGO 221-615s for ground.
    - Supercap fit, if the PHV stays.
- **ICM v2:** 71 × 53 × 21.6 mm, snap-fit lid, LED light bar, J2 notch, RP-SMA bulkhead. A latch broke the first time the lid came off.
  - Next ICM housing: wait for the PCB STEP from KiCad, then:
    - Snap hooks: 45° release face, 0.5 mm engagement, root fillets (1.0 mm inner, 0.6 mm outer), 10 mm arms, print in PETG.
    - A reachable silence/pairing button, not behind a poke hole.
    - A speaker instead of the piezo.
    - LED symbols on the lid.

## Requirements format (reviewer rules)
- Feature names are capability qualities.
- No parentheses in requirements.
- One narrow requirement per row.
- Write operational requirements, not test protocols.
- Justify every number.
- Cite standards consistently.
- Write the rationale for the client.
- Citations:
  - 49 CFR 393.11: FMVSS 108 for lamps.
  - 49 CFR 393.28: wiring per SAE J1292.
  - 49 CFR 393.43(d): breakaway brakes.
  - ISO 16750-2: jump start, 24 V for 60 s.
  - IEC 60529: IP67 / IPX6.
- AF1.0: no more than $1,750 per trailer, about the cost of one shop rewire.
  - CurrentCost: Midwest average $1,750, a 6–8 h job.
  - Precision Custom Services: $500–$3,000.

## Open tests
- 12 V charge line: test with a trailer or tester plugged in, then with the brake pressed, then check the voltage under a 1 kΩ load.
  - If it stays dead: interposer load resistors (plan item 18), or a separate fused battery feed through a relay (item 21).
- Lamp-out warnings.
- Key-off behavior and hazards.

## Extra working rule
- When rephrasing my writing, keep my sentence shape and voice, change only the problem part, and give a few short options.