#include "emk_encode.h"

#include "emk_adapter.h"
#include "h264_encoder.h"
#include "libs/log/log.h"
#include "net_common/net_common.h"

#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define EMK_TARGET_FPS 25
#define EMK_LOW_LATENCY_GOP 6

static pthread_t s_thread;
static int s_started;
static int s_running;
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned char *s_i420;
static int s_i420_cap;
static int s_width;
static int s_height;
static unsigned int s_frame_no;
static uint64_t s_generation;

static int encode_running(void)
{
	int running;

	pthread_mutex_lock(&s_lock);
	running = s_running;
	pthread_mutex_unlock(&s_lock);
	return running;
}

static uint64_t monotonic_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000ULL +
	       (uint64_t)ts.tv_nsec / 1000000ULL;
}

static stream_info_t *primary_stream(void)
{
	int i;

	for (i = 0; i < g_config.stream_count; ++i) {
		if (g_config.streams[i].id == 101)
			return &g_config.streams[i];
	}
	return g_config.stream_count > 0 ? &g_config.streams[0] : NULL;
}

void emk_encode_publish_i420(const unsigned char *i420, int width, int height,
			     unsigned int frame_no)
{
	int bytes;
	unsigned char *p;

	if (!i420 || width <= 0 || height <= 0)
		return;
	bytes = width * height * 3 / 2;
	pthread_mutex_lock(&s_lock);
	if (s_i420_cap < bytes) {
		p = realloc(s_i420, (size_t)bytes);
		if (!p) {
			pthread_mutex_unlock(&s_lock);
			return;
		}
		s_i420 = p;
		s_i420_cap = bytes;
	}
	memcpy(s_i420, i420, (size_t)bytes);
	s_width = width;
	s_height = height;
	s_frame_no = frame_no;
	s_generation++;
	pthread_mutex_unlock(&s_lock);
}

static int copy_latest(unsigned char **dst, int *cap, int *width, int *height,
		       unsigned int *frame_no, uint64_t *generation)
{
	int bytes;
	unsigned char *p;
	int rc = 0;

	pthread_mutex_lock(&s_lock);
	if (!s_i420 || s_width <= 0 || s_height <= 0 ||
	    s_generation == *generation)
		goto out;
	bytes = s_width * s_height * 3 / 2;
	if (*cap < bytes) {
		p = realloc(*dst, (size_t)bytes);
		if (!p)
			goto out;
		*dst = p;
		*cap = bytes;
	}
	memcpy(*dst, s_i420, (size_t)bytes);
	*width = s_width;
	*height = s_height;
	*frame_no = s_frame_no;
	*generation = s_generation;
	rc = 1;
out:
	pthread_mutex_unlock(&s_lock);
	return rc;
}

static void *encode_main(void *opaque)
{
	h264_encoder_t *encoder = NULL;
	unsigned char *i420 = NULL;
	int i420_cap = 0;
	int encoder_width = 0;
	int encoder_height = 0;
	int encoder_fps = 0;
	uint64_t generation = 0;

	(void)opaque;
	LOGI("[EMK] encode thread started");
	while (encode_running()) {
		stream_info_t *stream = primary_stream();
		const unsigned char *nalu = NULL;
		int nalu_size = 0;
		int width = 0;
		int height = 0;
		int fps = EMK_TARGET_FPS;
		int bitrate = 400000;
		int gop = EMK_LOW_LATENCY_GOP;
		int force_key;
		unsigned int frame_no = 0;

		if (!copy_latest(&i420, &i420_cap, &width, &height, &frame_no,
				 &generation)) {
			struct timespec idle = { 0, 2 * 1000 * 1000 };
			nanosleep(&idle, NULL);
			continue;
		}
		(void)frame_no;
		if (stream) {
			if (stream->max_frame_rate > 0 &&
			    stream->max_frame_rate < fps)
				fps = stream->max_frame_rate;
			if (stream->bit_rate > 0)
				bitrate = stream->bit_rate;
			if (stream->gop_size > 0 &&
			    stream->gop_size < gop)
				gop = stream->gop_size;
		}
		if (fps < 1)
			fps = 1;
		if (gop < 1)
			gop = 1;

		if (!encoder || encoder_width != width ||
		    encoder_height != height || encoder_fps != fps) {
			h264_encoder_destroy(encoder);
			encoder = h264_encoder_create(width, height, fps,
						     bitrate, gop);
			if (!encoder) {
				LOGW("[EMK] encoder create failed %dx%d", width,
				     height);
				continue;
			}
			encoder_width = width;
			encoder_height = height;
			encoder_fps = fps;
			force_key = 1;
		} else {
			force_key = emk_adapter_take_idr_request();
		}

		if (h264_encoder_encode(encoder, i420, force_key, &nalu,
					&nalu_size) == 0 &&
		    nalu && nalu_size > 0) {
			emk_adapter_push_h264(nalu, (size_t)nalu_size,
					      monotonic_ms());
		}
	}
	h264_encoder_destroy(encoder);
	free(i420);
	LOGI("[EMK] encode thread stopped");
	return NULL;
}

int emk_encode_start(void)
{
	if (s_started)
		return 0;
	pthread_mutex_lock(&s_lock);
	s_running = 1;
	pthread_mutex_unlock(&s_lock);
	if (pthread_create(&s_thread, NULL, encode_main, NULL) != 0) {
		pthread_mutex_lock(&s_lock);
		s_running = 0;
		pthread_mutex_unlock(&s_lock);
		return -1;
	}
	s_started = 1;
	return 0;
}

void emk_encode_stop(void)
{
	if (!s_started)
		return;
	pthread_mutex_lock(&s_lock);
	s_running = 0;
	pthread_mutex_unlock(&s_lock);
	pthread_join(s_thread, NULL);
	pthread_mutex_lock(&s_lock);
	free(s_i420);
	s_i420 = NULL;
	s_i420_cap = 0;
	s_width = 0;
	s_height = 0;
	s_generation = 0;
	pthread_mutex_unlock(&s_lock);
	s_started = 0;
}
