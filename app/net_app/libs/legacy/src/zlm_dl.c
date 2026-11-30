#include "zlm_dl.h"

#include "libs/log/log.h"

#include "mk_mediakit.h"

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/stat.h>

#define ZLM_SO_PATH "/usr/lib/net_app/libmk_api.so"

/* mk_frame.h exports these from libmk_api.so; provide them locally now
 * that the so is dlopen'd. mk_media_init_video: 0=H264, 1=H265. */
const int MKCodecH264 = 0;
const int MKCodecH265 = 1;

static void *s_zlm;

#define LOAD(name)                                                             \
	do {                                                                   \
		*(void **)(&p_##name) = dlsym(s_zlm, #name);                   \
		if (!p_##name) {                                               \
			LOGE("[ZLM] dlsym %s: %s", #name, dlerror());          \
			return -1;                                             \
		}                                                              \
	} while (0)

static void(API_CALL *p_mk_env_init)(const mk_config *);
static void(API_CALL *p_mk_stop_all_server)(void);
static uint16_t(API_CALL *p_mk_http_server_start)(uint16_t, int);
static uint16_t(API_CALL *p_mk_rtsp_server_start)(uint16_t, int);
static uint16_t(API_CALL *p_mk_rtc_server_start)(uint16_t);
static void(API_CALL *p_mk_webrtc_get_answer_sdp)(void *,
						  on_mk_webrtc_get_answer_sdp,
						  const char *, const char *,
						  const char *);
static mk_ini(API_CALL *p_mk_ini_default)(void);
static void(API_CALL *p_mk_ini_set_option)(mk_ini, const char *, const char *);
static void(API_CALL *p_mk_events_listen)(const mk_events *);
static mk_media(API_CALL *p_mk_media_create)(const char *, const char *,
					     const char *, float, int, int);
static void(API_CALL *p_mk_media_release)(mk_media);
static mk_track(API_CALL *p_mk_track_create)(int, codec_args *);
static void(API_CALL *p_mk_media_init_track)(mk_media, mk_track);
static void(API_CALL *p_mk_track_unref)(mk_track);
static int(API_CALL *p_mk_media_init_video)(mk_media, int, int, int, float,
					    int);
static void(API_CALL *p_mk_media_init_complete)(mk_media);
static int(API_CALL *p_mk_media_input_h264)(mk_media, const void *, int,
					    uint64_t, uint64_t);
static void(API_CALL *p_mk_media_input_yuv)(mk_media, const char *[3], int[3],
					    uint64_t);
static int(API_CALL *p_mk_media_total_reader_count)(mk_media);
static void(API_CALL *p_mk_media_set_on_regist)(mk_media,
						on_mk_media_source_regist,
						void *);
static const char *(API_CALL *p_mk_media_info_get_schema)(const mk_media_info);
static const char *(API_CALL *p_mk_media_info_get_app)(const mk_media_info);
static const char *(API_CALL *p_mk_media_info_get_stream)(const mk_media_info);
static const char *(API_CALL *p_mk_media_source_get_stream)(
	const mk_media_source);
static const char *(API_CALL *p_mk_sock_info_local_ip)(const mk_sock_info,
						       char *);
static void(API_CALL *p_mk_auth_invoker_do)(const mk_auth_invoker, const char *);
static int(API_CALL *p_mk_recorder_start_task)(const char *, const char *,
					       const char *, const char *,
					       uint32_t, uint32_t);

int zlm_dl_open(void)
{
	Dl_info info;
	struct stat st;
	const char *path = ZLM_SO_PATH;
	void *sym;

	if (s_zlm)
		return 0;
	s_zlm = dlopen(ZLM_SO_PATH, RTLD_NOW | RTLD_GLOBAL);
	if (!s_zlm) {
		LOGE("[ZLM] dlopen %s: %s", ZLM_SO_PATH, dlerror());
		return -1;
	}
	LOAD(mk_env_init);
	LOAD(mk_stop_all_server);
	LOAD(mk_http_server_start);
	LOAD(mk_rtsp_server_start);
	LOAD(mk_rtc_server_start);
	LOAD(mk_webrtc_get_answer_sdp);
	LOAD(mk_ini_default);
	LOAD(mk_ini_set_option);
	LOAD(mk_events_listen);
	LOAD(mk_media_create);
	LOAD(mk_media_release);
	LOAD(mk_track_create);
	LOAD(mk_media_init_track);
	LOAD(mk_track_unref);
	LOAD(mk_media_init_video);
	LOAD(mk_media_init_complete);
	LOAD(mk_media_input_h264);
	LOAD(mk_media_input_yuv);
	LOAD(mk_media_total_reader_count);
	LOAD(mk_media_set_on_regist);
	LOAD(mk_media_info_get_schema);
	LOAD(mk_media_info_get_app);
	LOAD(mk_media_info_get_stream);
	LOAD(mk_media_source_get_stream);
	LOAD(mk_sock_info_local_ip);
	LOAD(mk_auth_invoker_do);
	LOAD(mk_recorder_start_task);

	sym = (void *)(uintptr_t)p_mk_media_input_yuv;
	if (dladdr(sym, &info) && info.dli_fname)
		path = info.dli_fname;
	if (stat(path, &st) == 0)
		LOGI("[ZLM] dlopen %s (%lld bytes)", path, (long long)st.st_size);
	else
		LOGI("[ZLM] dlopen %s", path);
	return 0;
}

void API_CALL mk_env_init(const mk_config *cfg)
{
	p_mk_env_init(cfg);
}

void API_CALL mk_stop_all_server(void)
{
	p_mk_stop_all_server();
}

uint16_t API_CALL mk_http_server_start(uint16_t port, int ssl)
{
	return p_mk_http_server_start(port, ssl);
}

uint16_t API_CALL mk_rtsp_server_start(uint16_t port, int ssl)
{
	return p_mk_rtsp_server_start(port, ssl);
}

uint16_t API_CALL mk_rtc_server_start(uint16_t port)
{
	return p_mk_rtc_server_start(port);
}

void API_CALL mk_webrtc_get_answer_sdp(void *user_data,
				       on_mk_webrtc_get_answer_sdp cb,
				       const char *type, const char *offer,
				       const char *url)
{
	p_mk_webrtc_get_answer_sdp(user_data, cb, type, offer, url);
}

mk_ini API_CALL mk_ini_default(void)
{
	return p_mk_ini_default();
}

void API_CALL mk_ini_set_option(mk_ini ini, const char *key, const char *value)
{
	p_mk_ini_set_option(ini, key, value);
}

void API_CALL mk_events_listen(const mk_events *events)
{
	p_mk_events_listen(events);
}

mk_media API_CALL mk_media_create(const char *vhost, const char *app,
				  const char *stream, float duration,
				  int hls_enabled, int mp4_enabled)
{
	return p_mk_media_create(vhost, app, stream, duration, hls_enabled,
				 mp4_enabled);
}

void API_CALL mk_media_release(mk_media ctx)
{
	p_mk_media_release(ctx);
}

mk_track API_CALL mk_track_create(int codec_id, codec_args *args)
{
	return p_mk_track_create(codec_id, args);
}

void API_CALL mk_media_init_track(mk_media ctx, mk_track track)
{
	p_mk_media_init_track(ctx, track);
}

void API_CALL mk_track_unref(mk_track track)
{
	p_mk_track_unref(track);
}

int API_CALL mk_media_init_video(mk_media ctx, int codec_id, int width,
				 int height, float fps, int bit_rate)
{
	return p_mk_media_init_video(ctx, codec_id, width, height, fps,
				     bit_rate);
}

void API_CALL mk_media_init_complete(mk_media ctx)
{
	p_mk_media_init_complete(ctx);
}

int API_CALL mk_media_input_h264(mk_media ctx, const void *data, int len,
				 uint64_t dts, uint64_t pts)
{
	return p_mk_media_input_h264(ctx, data, len, dts, pts);
}

void API_CALL mk_media_input_yuv(mk_media ctx, const char *yuv[3],
				 int linesize[3], uint64_t cts)
{
	p_mk_media_input_yuv(ctx, yuv, linesize, cts);
}

int API_CALL mk_media_total_reader_count(mk_media ctx)
{
	return p_mk_media_total_reader_count(ctx);
}

void API_CALL mk_media_set_on_regist(mk_media ctx, on_mk_media_source_regist cb,
				     void *user_data)
{
	p_mk_media_set_on_regist(ctx, cb, user_data);
}

const char *API_CALL mk_media_info_get_schema(const mk_media_info ctx)
{
	return p_mk_media_info_get_schema(ctx);
}

const char *API_CALL mk_media_info_get_app(const mk_media_info ctx)
{
	return p_mk_media_info_get_app(ctx);
}

const char *API_CALL mk_media_info_get_stream(const mk_media_info ctx)
{
	return p_mk_media_info_get_stream(ctx);
}

const char *API_CALL mk_media_source_get_stream(const mk_media_source ctx)
{
	return p_mk_media_source_get_stream(ctx);
}

const char *API_CALL mk_sock_info_local_ip(const mk_sock_info ctx, char *buf)
{
	return p_mk_sock_info_local_ip(ctx, buf);
}

void API_CALL mk_auth_invoker_do(const mk_auth_invoker ctx, const char *err_msg)
{
	p_mk_auth_invoker_do(ctx, err_msg);
}

int API_CALL mk_recorder_start_task(const char *vhost, const char *app,
				    const char *stream, const char *path,
				    uint32_t back_ms, uint32_t forward_ms)
{
	return p_mk_recorder_start_task(vhost, app, stream, path, back_ms,
					forward_ms);
}
