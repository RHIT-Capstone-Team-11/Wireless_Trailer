#pragma once

/*
 * otm_status: the OTM's status reports to the ICM (docs/system_plan.md items 12, 13, 16; docs/demo_plan.md
 * order step 4). OTM build only.
 *
 * - Reads feed A, feed B and the supercap on ADC1 every OTM_STATUS_SAMPLE_PERIOD_MS. A feed is present
 *   above OTM_FEED_ON_THRESHOLD_MV and absent below OTM_FEED_OFF_THRESHOLD_MV (board_config.h).
 * - Sends COMM_MSG_TELEMTRY every OTM_STATUS_REPORT_PERIOD_MS, and at once when a feed comes or goes.
 * - Both feeds gone = POWER_LOST: the report is resent every OTM_STATUS_POWER_LOST_RESEND_MS until the
 *   ICM's radio acknowledges one (decision 3 in docs/demo_plan.md); the supercap keeps the OTM running.
 * - Lamp faults are always reported as none: lamp-fault detection is left out of the demo (decision 9).
 * - Nothing is sent while the OTM isn't paired.
 */

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#if defined(ROLE_OTM)

#define OTM_STATUS_SAMPLE_PERIOD_MS         (10U)
#define OTM_STATUS_REPORT_PERIOD_MS         (1000U)   /* system_plan item 16 */
#define OTM_STATUS_POWER_LOST_RESEND_MS     (20U)     /* "every few ms, not continuously" (item 12) */

/** @brief Set up the ADC channels and start sampling and reporting. Call after trailer_wireless_init(). */
esp_err_t otm_status_init(void);

/**
 * @brief Latest readings.
 * @param out_feeds  COMM_FEED_* bits (comm_protocol.h); may be NULL
 * @param out_cap_mv Supercap voltage in mV; may be NULL
 * @return false before the first sample.
 */
bool otm_status_get(uint8_t *out_feeds, uint16_t *out_cap_mv);

#ifdef UNIT_TEST
/* Test-only hooks (built only with -DUNIT_TEST). */
/** @brief Feed voltage (mV) for a voltage at the ADC pin (mV), through the feed divider. */
uint32_t otm_status_test_feed_mv(uint32_t pin_mv);
/** @brief New present/absent state for one feed, given its previous state and its voltage. */
bool otm_status_test_feed_present(bool was_present, uint32_t feed_mv);
/** @brief Status reports sent so far, and the feeds bits in the last one. */
uint32_t otm_status_test_send_count(void);
uint8_t otm_status_test_last_feeds(void);
#endif

#endif /* ROLE_OTM */
