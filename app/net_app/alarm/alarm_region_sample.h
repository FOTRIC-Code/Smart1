#ifndef NET_APP_ALARM_REGION_SAMPLE_H
#define NET_APP_ALARM_REGION_SAMPLE_H

#include "net_common/net_common.h"

#include <stdint.h>

/*
 * Overlay (live-view / stream) polygons -> latest raw-frame pixels.
 * Alarm-only: thermal does not sample regions.
 */
int alarm_map_regions_to_raw(const alarm_region_t *in, int in_count,
			     int raw_w, int raw_h, alarm_region_t *out,
			     int *out_count);
/*
 * Max temperature inside usable overlay polygons. Returns -1 when there is
 * no usable region, mapping fails, or the frame/LUT is missing.
 */
int alarm_region_max_temp(const alarm_region_t *regions, int region_count,
			  float *temp_celsius);

#endif
