#include "thermal/thermal_uvc_bridge.h"

#include "IRtekUVCSDK/IRtekUVCSDK.h"
#include "libs/irtek/irtek_uvc_dl.h"
#include "libs/log/log.h"
#include "net_common/net_common.h"
#include "video_process/image_convert.h"

extern "C" {
#include "time/time_util.h"
}

#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <unistd.h>

extern "C" {
net_app_config_t g_config;
system_status_t g_system_status;

void log_write(log_level_t level, const char *file, const char *func,
	       int line, const char *fmt, ...)
{
	(void)level;
	(void)file;
	(void)func;
	(void)line;
	(void)fmt;
}

void net_common_set_global_temps(const net_global_temps_t *temps)
{
	(void)temps;
}

int image_transform_bgr(const uint8_t *src, int w, int h, int flip_mode,
			int rotation, uint8_t *dst, int *out_w, int *out_h)
{
	(void)src;
	(void)flip_mode;
	(void)rotation;
	(void)dst;
	if (out_w)
		*out_w = w;
	if (out_h)
		*out_h = h;
	return 0;
}

void image_transform_point(int x, int y, int w, int h, int flip_mode,
			   int rotation, int *out_x, int *out_y,
			   int *out_w, int *out_h)
{
	(void)flip_mode;
	(void)rotation;
	if (out_x)
		*out_x = x;
	if (out_y)
		*out_y = y;
	if (out_w)
		*out_w = w;
	if (out_h)
		*out_h = h;
}
}

namespace
{
struct MockState {
	std::mutex mu;
	std::condition_variable cv;

	std::atomic<int> sdk_init_calls { 0 };
	std::atomic<int> sdk_cleanup_calls { 0 };
	std::atomic<int> login_path_calls { 0 };
	std::atomic<int> login_vid_calls { 0 };
	std::atomic<int> logout_calls { 0 };
	std::atomic<int> get_lens_calls { 0 };
	std::atomic<int> get_thermal_params_calls { 0 };
	std::atomic<int> get_thermal_range_calls { 0 };
	std::atomic<int> get_image_params_calls { 0 };
	std::atomic<int> stream_start_calls { 0 };
	std::atomic<int> stream_stop_calls { 0 };
	std::atomic<int> calibrate_calls { 0 };
	std::atomic<int> preset_palettes_calls { 0 };
	std::atomic<int> palette_get_calls { 0 };
	std::atomic<int> gain_get_calls { 0 };

	bool get_lens_ok = false;
	int get_lens_delay_ms = 0;
	bool in_get_lens = false;
	bool release_get_lens = true;

	void reset()
	{
		sdk_init_calls = 0;
		sdk_cleanup_calls = 0;
		login_path_calls = 0;
		login_vid_calls = 0;
		logout_calls = 0;
		get_lens_calls = 0;
		get_thermal_params_calls = 0;
		get_thermal_range_calls = 0;
		get_image_params_calls = 0;
		stream_start_calls = 0;
		stream_stop_calls = 0;
		calibrate_calls = 0;
		preset_palettes_calls = 0;
		palette_get_calls = 0;
		gain_get_calls = 0;
		std::lock_guard<std::mutex> lk(mu);
		get_lens_ok = false;
		get_lens_delay_ms = 0;
		in_get_lens = false;
		release_get_lens = true;
	}
};

MockState g_mock;
int g_dummy_handle = 42;
}

extern "C" {

int irtek_uvc_dl_open(void)
{
	return 0;
}

INT32 uvc_sdk_init()
{
	++g_mock.sdk_init_calls;
	return UVC_EC_OK;
}

INT32 uvc_enable_log(bool enable)
{
	(void)enable;
	return UVC_EC_OK;
}

INT32 uvc_sdk_cleanup()
{
	++g_mock.sdk_cleanup_calls;
	return UVC_EC_OK;
}

INT32 uvc_get_uvc_list(uvc_device *devices, USHORT capacity, USHORT *count)
{
	if (!devices || capacity == 0 || !count)
		return UVC_EC_FAIL;
	std::memset(&devices[0], 0, sizeof(devices[0]));
	devices[0].vid = 0x0603;
	devices[0].pid = 0x8612;
	devices[0].path[0] = 0x01;
	devices[0].path[1] = 0x01;
	devices[0].path[2] = 0x02;
	*count = 1;
	return UVC_EC_OK;
}

INT32 uvc_set_hotplug_callback(on_uvc_found_cb cb)
{
	(void)cb;
	return UVC_EC_OK;
}

INT32 uvc_login(USHORT vid, USHORT pid, HANDLE *handle)
{
	(void)vid;
	(void)pid;
	++g_mock.login_vid_calls;
	if (handle)
		*handle = &g_dummy_handle;
	return UVC_EC_OK;
}

INT32 uvc_login_by_path(BYTE *path, USHORT len, HANDLE *handle)
{
	(void)path;
	(void)len;
	++g_mock.login_path_calls;
	if (handle)
		*handle = &g_dummy_handle;
	return UVC_EC_OK;
}

INT32 uvc_logout(HANDLE *handle)
{
	++g_mock.logout_calls;
	if (handle)
		*handle = nullptr;
	return UVC_EC_OK;
}

INT32 uvc_get_frame_list(HANDLE handle, uvc_frame_info *frames,
			 USHORT capacity, USHORT *count)
{
	(void)handle;
	if (!frames || capacity == 0 || !count)
		return UVC_EC_FAIL;
	std::memset(&frames[0], 0, sizeof(frames[0]));
	frames[0].width = 256;
	frames[0].height = 192;
	frames[0].interface_num = 3;
	frames[0].alt_setting = 1;
	frames[0].frame_index = 1;
	frames[0].format_index = 1;
	*count = 1;
	return UVC_EC_OK;
}

INT32 uvc_set_stream_callback(HANDLE handle, uvc_frame_info *frame,
			      on_frame_received_cb cb)
{
	(void)handle;
	(void)frame;
	if (cb)
		++g_mock.stream_start_calls;
	else
		++g_mock.stream_stop_calls;
	return UVC_EC_OK;
}

INT32 uvc_get_lens_info(HANDLE handle, uvc_lens_info *info)
{
	(void)handle;
	++g_mock.get_lens_calls;
	bool ok = false;
	int delay_ms = 0;
	{
		std::unique_lock<std::mutex> lk(g_mock.mu);
		g_mock.in_get_lens = true;
		ok = g_mock.get_lens_ok;
		delay_ms = g_mock.get_lens_delay_ms;
		g_mock.cv.notify_all();
		g_mock.cv.wait(lk, [] { return g_mock.release_get_lens; });
	}
	if (delay_ms > 0)
		usleep(static_cast<useconds_t>(delay_ms) * 1000U);
	if (ok && info) {
		std::memset(info, 0, sizeof(*info));
		info->ranges_count = 1;
		info->range_map[0].id = 1;
		info->range_map[0].range.min = -20.0f;
		info->range_map[0].range.max = 150.0f;
		return UVC_EC_OK;
	}
	return UVC_EC_FAIL;
}

INT32 uvc_thermal_calibrate(HANDLE handle)
{
	(void)handle;
	++g_mock.calibrate_calls;
	return UVC_EC_OK;
}

INT32 uvc_get_thermal_shutter_mode(HANDLE handle, uvc_enum_shutter_mode *mode)
{
	(void)handle;
	if (mode)
		*mode = uvc_enum_shutter_mode::AUTOMATIC;
	return UVC_EC_OK;
}

INT32 uvc_set_thermal_shutter_mode(HANDLE handle, const uvc_enum_shutter_mode *mode)
{
	(void)handle;
	(void)mode;
	return UVC_EC_OK;
}

INT32 uvc_get_thermal_shutter_time(HANDLE handle, USHORT *minutes)
{
	(void)handle;
	if (minutes)
		*minutes = 1;
	return UVC_EC_OK;
}

INT32 uvc_set_thermal_shutter_time(HANDLE handle, const USHORT *minutes)
{
	(void)handle;
	(void)minutes;
	return UVC_EC_OK;
}

INT32 uvc_get_thermal_range(HANDLE handle, USHORT *range_id)
{
	(void)handle;
	++g_mock.get_thermal_range_calls;
	if (range_id)
		*range_id = 1;
	return UVC_EC_FAIL;
}

INT32 uvc_set_thermal_range(HANDLE handle, const USHORT *range_id)
{
	(void)handle;
	(void)range_id;
	return UVC_EC_OK;
}

INT32 uvc_get_thermal_params(HANDLE handle, uvc_thermal_params *params)
{
	(void)handle;
	(void)params;
	++g_mock.get_thermal_params_calls;
	return UVC_EC_FAIL;
}

INT32 uvc_set_thermal_params(HANDLE handle, const uvc_thermal_params *params)
{
	(void)handle;
	(void)params;
	return UVC_EC_OK;
}

INT32 uvc_get_image_params(HANDLE handle, uvc_image_params *params)
{
	(void)handle;
	(void)params;
	++g_mock.get_image_params_calls;
	return UVC_EC_FAIL;
}

INT32 uvc_set_image_params(HANDLE handle, const uvc_image_params *params)
{
	(void)handle;
	(void)params;
	return UVC_EC_OK;
}

INT32 uvc_set_thermal_color_dist(HANDLE handle, const uvc_enum_color_dist_type *dist)
{
	(void)handle;
	(void)dist;
	return UVC_EC_OK;
}

INT32 uvc_get_thermal_palette(HANDLE handle, uvc_palette *pal)
{
	(void)handle;
	(void)pal;
	++g_mock.palette_get_calls;
	return UVC_EC_OK;
}

INT32 uvc_set_thermal_palette(HANDLE handle, const uvc_palette *pal)
{
	(void)handle;
	(void)pal;
	return UVC_EC_OK;
}

INT32 uvc_get_thermal_gain(HANDLE handle, uvc_thermal_gain *gain)
{
	(void)handle;
	(void)gain;
	++g_mock.gain_get_calls;
	return UVC_EC_OK;
}

INT32 uvc_set_thermal_gain(HANDLE handle, const uvc_thermal_gain *gain)
{
	(void)handle;
	(void)gain;
	return UVC_EC_OK;
}

INT32 uvc_get_thermal_preset_palettes(HANDLE handle, uvc_preset_palettes *list)
{
	(void)handle;
	(void)list;
	++g_mock.preset_palettes_calls;
	return UVC_EC_OK;
}

INT32 uvc_get_thermal_image_from_frame(HANDLE handle, const uvc_frame_data *in,
				       const uvc_enum_color_space_type *cs,
				       uvc_frame_data *out,
				       uvc_thermal_image_info *info)
{
	(void)handle;
	(void)in;
	(void)cs;
	(void)out;
	(void)info;
	return UVC_EC_FAIL;
}

INT32 uvc_get_thermal_sr(HANDLE handle, uvc_enum_sr_mode *sr)
{
	(void)handle;
	if (sr)
		*sr = uvc_enum_sr_mode::NONE;
	return UVC_EC_OK;
}

INT32 uvc_set_thermal_sr(HANDLE handle, const uvc_enum_sr_mode *sr)
{
	(void)handle;
	(void)sr;
	return UVC_EC_OK;
}

} // extern "C"

static void test_async_start_and_interruptible_stop()
{
	g_mock.reset();
	std::memset(&g_system_status, 0, sizeof(g_system_status));
	{
		std::lock_guard<std::mutex> lk(g_mock.mu);
		g_mock.get_lens_ok = false;
		g_mock.get_lens_delay_ms = 0;
		g_mock.release_get_lens = false;
	}

	/* 1. start() returns immediately even though the worker blocks in get_lens_info. */
	const uint64_t t0 = time_mono_us();
	assert(thermal_uvc_provider_start() == 0);
	const uint64_t start_ms = (time_mono_us() - t0) / 1000ULL;
	assert(start_ms < 100);

	/* Wait until worker has logged in and entered uvc_get_lens_info. */
	{
		std::unique_lock<std::mutex> lk(g_mock.mu);
		assert(g_mock.cv.wait_for(lk, std::chrono::seconds(2),
					  [] { return g_mock.in_get_lens; }));
	}

	/* 2. A second start() (as called by video_process capture thread) also returns
	 * immediately instead of blocking behind _lifecycle_mutex. */
	const uint64_t t1 = time_mono_us();
	assert(thermal_uvc_provider_start() == 0);
	const uint64_t retry_ms = (time_mono_us() - t1) / 1000ULL;
	assert(retry_ms < 50);

	/* 3. Simulate SIGTERM + stop() while get_lens_info is in flight.
	 * Release the in-flight call after 80ms; stop() must abort remaining GETs
	 * and attempts, log out cleanly, and finish quickly. */
	g_system_status.exit_flag = 1;
	std::thread releaser([] {
		usleep(80 * 1000);
		std::lock_guard<std::mutex> lk(g_mock.mu);
		g_mock.release_get_lens = true;
		g_mock.cv.notify_all();
	});

	const uint64_t t2 = time_mono_us();
	thermal_uvc_provider_stop();
	const uint64_t stop_ms = (time_mono_us() - t2) / 1000ULL;
	releaser.join();

	assert(stop_ms >= 50 && stop_ms < 500);
	assert(g_mock.login_path_calls.load() == 1);
	assert(g_mock.get_lens_calls.load() == 1);
	assert(g_mock.get_thermal_params_calls.load() == 0);
	assert(g_mock.get_thermal_range_calls.load() == 0);
	assert(g_mock.get_image_params_calls.load() == 0);
	assert(g_mock.stream_start_calls.load() == 0);
	assert(g_mock.logout_calls.load() == 1);
	assert(g_mock.sdk_cleanup_calls.load() == 1);
}

static void test_normal_async_open_and_restart()
{
	g_mock.reset();
	std::memset(&g_system_status, 0, sizeof(g_system_status));
	{
		std::lock_guard<std::mutex> lk(g_mock.mu);
		g_mock.get_lens_ok = true;
		g_mock.release_get_lens = true;
	}

	for (int round = 0; round < 2; ++round) {
		assert(thermal_uvc_provider_start() == 0);
		int w = 0;
		int h = 0;
		bool ready = false;
		for (int i = 0; i < 100; ++i) {
			if (thermal_uvc_provider_get_native_size(&w, &h) == 0) {
				ready = true;
				break;
			}
			usleep(10 * 1000);
		}
		assert(ready);
		assert(w == 256 && h == 192);

		thermal_uvc_provider_stop();
	}

	assert(g_mock.sdk_init_calls.load() == 2);
	assert(g_mock.sdk_cleanup_calls.load() == 2);
	assert(g_mock.stream_start_calls.load() == 2);
	assert(g_mock.stream_stop_calls.load() == 2);
	assert(g_mock.logout_calls.load() == 2);
}

static void test_interruptible_ready_delay()
{
	g_mock.reset();
	std::memset(&g_system_status, 0, sizeof(g_system_status));
	{
		std::lock_guard<std::mutex> lk(g_mock.mu);
		g_mock.get_lens_ok = false;
		g_mock.get_lens_delay_ms = 0;
		g_mock.release_get_lens = true;
	}

	assert(thermal_uvc_provider_start() == 0);
	/* Wait until attempt 1 has failed all 4 GETs and entered the 250ms delay. */
	for (int i = 0; i < 100 && g_mock.get_image_params_calls.load() == 0; ++i) {
		usleep(5 * 1000);
	}
	assert(g_mock.get_image_params_calls.load() >= 1);

	/* stop() must wake wait_ready_delay_ms() immediately instead of waiting 250ms. */
	const uint64_t t0 = time_mono_us();
	thermal_uvc_provider_stop();
	const uint64_t stop_ms = (time_mono_us() - t0) / 1000ULL;

	assert(stop_ms < 100);
	assert(g_mock.logout_calls.load() == 1);
	assert(g_mock.get_lens_calls.load() == 1);
}

static void test_http_getters_rejected_during_exit()
{
	g_mock.reset();
	std::memset(&g_system_status, 0, sizeof(g_system_status));
	{
		std::lock_guard<std::mutex> lk(g_mock.mu);
		g_mock.get_lens_ok = true;
		g_mock.release_get_lens = true;
	}

	assert(thermal_uvc_provider_start() == 0);
	int w = 0;
	int h = 0;
	bool ready = false;
	for (int i = 0; i < 100; ++i) {
		if (thermal_uvc_provider_get_native_size(&w, &h) == 0) {
			ready = true;
			break;
		}
		usleep(10 * 1000);
	}
	assert(ready);

	/* Once exit_flag is raised, HTTP-facing UVC getters/calibrate must fail
	 * immediately without issuing new SDK USB transfers or blocking stop(). */
	g_system_status.exit_flag = 1;
	thermal_preset_palette_t palettes[4] {};
	int count = 0;
	int colors[NET_MAX_PALETTE_COLORS] {};
	float min_k = 0.0f;
	float max_k = 0.0f;
	assert(thermal_uvc_provider_calibrate() == -1);
	assert(thermal_uvc_provider_get_preset_palettes(palettes, 4, &count) == -1);
	assert(thermal_uvc_provider_get_preset_palette_colors(0, colors, NET_MAX_PALETTE_COLORS, &count) == -1);
	assert(thermal_uvc_provider_get_live_gain(&min_k, &max_k) == -1);
	assert(g_mock.calibrate_calls.load() == 0);
	assert(g_mock.preset_palettes_calls.load() == 0);
	assert(g_mock.palette_get_calls.load() == 0);
	assert(g_mock.gain_get_calls.load() == 0);

	thermal_uvc_provider_stop();
	assert(g_mock.logout_calls.load() == 1);
}

static void test_slow_timeout_early_bail_and_stop_clears_settle()
{
	g_mock.reset();
	std::memset(&g_system_status, 0, sizeof(g_system_status));
	{
		std::lock_guard<std::mutex> lk(g_mock.mu);
		g_mock.get_lens_ok = false;
		g_mock.get_lens_delay_ms = 1020;
		g_mock.release_get_lens = true;
	}

	assert(thermal_uvc_provider_start() == 0);
	/* Two slow timeouts (~2.3s total) must bail out and arm settle instead
	 * of burning all 8 attempts (~8.5s+ here, ~42s on hardware). */
	for (int i = 0; i < 400 && g_mock.logout_calls.load() == 0; ++i) {
		usleep(10 * 1000);
	}
	assert(g_mock.logout_calls.load() == 1);
	assert(g_mock.get_lens_calls.load() == 2);
	assert(g_mock.get_thermal_params_calls.load() == 0);
	assert(g_mock.get_thermal_range_calls.load() == 0);
	assert(g_mock.get_image_params_calls.load() == 0);

	/* stop() must clear the 3s open settle so a fresh start() opens right away. */
	thermal_uvc_provider_stop();

	{
		std::lock_guard<std::mutex> lk(g_mock.mu);
		g_mock.get_lens_ok = true;
		g_mock.get_lens_delay_ms = 0;
	}
	const uint64_t t0 = time_mono_us();
	assert(thermal_uvc_provider_start() == 0);
	int w = 0;
	int h = 0;
	bool ready = false;
	for (int i = 0; i < 50; ++i) {
		if (thermal_uvc_provider_get_native_size(&w, &h) == 0) {
			ready = true;
			break;
		}
		usleep(10 * 1000);
	}
	const uint64_t open_ms = (time_mono_us() - t0) / 1000ULL;
	assert(ready);
	assert(open_ms < 500);
	thermal_uvc_provider_stop();
}

int main()
{
	test_async_start_and_interruptible_stop();
	test_interruptible_ready_delay();
	test_http_getters_rejected_during_exit();
	test_slow_timeout_early_bail_and_stop_clears_settle();
	test_normal_async_open_and_restart();
	std::printf("thermal uvc async stop: ok\n");
	return 0;
}
