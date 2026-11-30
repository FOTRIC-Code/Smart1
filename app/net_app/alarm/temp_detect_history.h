#ifndef NET_APP_TEMP_DETECT_HISTORY_H
#define NET_APP_TEMP_DETECT_HISTORY_H

#include <stdint.h>

#define TEMP_DETECT_HISTORY_CAPACITY 10
#define TEMP_DETECT_MINUTE_CAPACITY 60
#define TEMP_DETECT_MINUTE_MIN_VALID 20

typedef struct temp_detect_minute {
	float readings[TEMP_DETECT_MINUTE_CAPACITY];
	int count;
} temp_detect_minute_t;

typedef struct temp_detect_sample {
	float temperature;
	uint64_t timestamp_us; /* wall clock, exported with the event */
	uint64_t mono_us; /* monotonic, slope Δt only */
} temp_detect_sample_t;

typedef struct temp_detect_history {
	temp_detect_sample_t samples[TEMP_DETECT_HISTORY_CAPACITY];
	int count;
} temp_detect_history_t;

void temp_detect_minute_reset(temp_detect_minute_t *minute);
void temp_detect_minute_add(temp_detect_minute_t *minute, float temperature);
int temp_detect_minute_median(const temp_detect_minute_t *minute, float *median);

void temp_detect_history_reset(temp_detect_history_t *history);
void temp_detect_history_add(temp_detect_history_t *history, float temperature,
			   uint64_t timestamp_us, uint64_t mono_us);
int temp_detect_history_trend(const temp_detect_history_t *history,
			    float *baseline, float *slope_per_min);

#endif
