#ifndef NET_APP_INTRUSION_MOTION_H
#define NET_APP_INTRUSION_MOTION_H

#include "net_common/net_common.h"

#include <stdint.h>

/* Between alarms, keep at most 10 s of raw frames and score against the
 * oldest. An alarm locks that frame and stops collecting. When the hold
 * ends, that second is not scored and is not stored. The next second starts
 * the new background and the scores that belong to it. A detector reset
 * drops the frames and the next frame starts a new series at 0.
 * intrusion_motion_take_series_reset() reports the drop once so the caller
 * can discard motion scores from the old series. */
#define INTRUSION_MOTION_READY 0
/* No accepted raw frame to copy. */
#define INTRUSION_MOTION_UNAVAILABLE -1
/* frame_no did not advance, or this second was a shutter step.
 * Nothing was scored. */
#define INTRUSION_MOTION_BASELINE -2

void intrusion_motion_reset(void);
/* Keep the background used by the latest READY sample until until_mono_us
 * (CLOCK_MONOTONIC). No new background frame is stored while it is held.
 * 0 when that frame is now held. -1 when there is none. */
int intrusion_motion_hold_background(uint64_t until_mono_us);
/* CLOCK_MONOTONIC time of the held background frame. 0 when nothing is held.
 * The intrusion MP4 starts at this frame. */
uint64_t intrusion_motion_background_mono_us(void);
/* 1 while a previous alarm round's background is still held. */
int intrusion_motion_is_holding(void);
/* 1 once after the held background was dropped or the history was cleared.
 * The next call returns 0 until that happens again. */
int intrusion_motion_take_series_reset(void);
void intrusion_motion_release_background(void);
/* Copy of the held background. Caller frees *out. -1 when nothing is held. */
int intrusion_motion_copy_background(uint16_t **out, size_t *count, int *width,
				     int *height);
/* motion is written only when the return value is INTRUSION_MOTION_READY.
 * regions are live-view pixels (same space as the WebRTC overlay).
 * Sampling runs only inside a usable polygon (>=3 points). Empty / unusable
 * region skips this second and never raises an alarm. */
int intrusion_motion_sample(int *motion, const alarm_region_t *regions,
			    int region_count);
int intrusion_motion_sample_at(int *motion, const alarm_region_t *regions,
			       int region_count, uint64_t now_mono_us);

#endif
