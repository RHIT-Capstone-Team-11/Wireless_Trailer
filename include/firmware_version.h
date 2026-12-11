#pragma once

/*
 * Firmware version, shared by the ICM and OTM builds (decided 2026-12-08: its own header).
 *
 * Format: date based, YYYY.MM.DD, with an optional .N for a second build on the same day
 * (docs/app_protocol.md section 5.5), e.g. "2026.12.08" or "2026.12.08.2".
 *
 * Change it by hand at each release. Don't generate it from the build date: an ICM and an OTM built on
 * different days would then report different versions and raise VERSION_MISMATCH (system_plan item 23)
 * even with identical code.
 */
#define FIRMWARE_VERSION    "2026.12.08"
