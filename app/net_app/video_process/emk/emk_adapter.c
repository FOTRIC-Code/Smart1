#include "emk_adapter.h"

#include "emk/emk.h"
#include "libs/log/log.h"
#include "net_common/net_common.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define EMK_STREAM_NAME "101"
#define EMK_POLL_MS 5
#define EMK_FRAME_MAX (2U * 1024U * 1024U)
#define EMK_PRERECORD_BYTES (8U * 1024U * 1024U)
#define EMK_ANSWER_CAP 32768

enum emk_command_type {
	EMK_COMMAND_RECORD,
	EMK_COMMAND_WEBRTC,
};

struct emk_command {
	enum emk_command_type type;
	struct emk_command *next;
	pthread_cond_t done_cond;
	int done;
	int result;
	union {
		struct {
			const char *path;
			unsigned int back_ms;
			unsigned int forward_ms;
		} record;
		struct {
			const char *offer;
			const char *stream;
			const char *candidate_ip;
			char *answer;
			char *errbuf;
			size_t errbuf_sz;
		} webrtc;
	} u;
};

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_wake = PTHREAD_COND_INITIALIZER;
static pthread_t s_thread;
static int s_started;
static int s_running;
static int s_start_done;
static int s_start_result;
static struct emk_command *s_cmd_head;
static struct emk_command *s_cmd_tail;
static unsigned char *s_frame;
static size_t s_frame_cap;
static size_t s_frame_len;
static uint64_t s_frame_pts_ms;
static uint64_t s_frame_gen;
static int s_need_idr;

static int adapter_running(void)
{
	int running;

	pthread_mutex_lock(&s_lock);
	running = s_running;
	pthread_mutex_unlock(&s_lock);
	return running;
}

static stream_info_t *runtime_stream(void)
{
	int i;

	for (i = 0; i < g_config.stream_count; ++i) {
		if (g_config.streams[i].id == 101)
			return &g_config.streams[i];
	}
	return g_config.stream_count > 0 ? &g_config.streams[0] : NULL;
}

static void emk_log_bridge(int level, const char *msg, void *user)
{
	(void)user;
	if (level <= EMK_LOG_ERROR)
		LOGE("[EMK] %s", msg);
	else if (level == EMK_LOG_WARN)
		LOGW("[EMK] %s", msg);
	else
		LOGI("[EMK] %s", msg);
}

static void command_complete(struct emk_command *cmd, int result)
{
	pthread_mutex_lock(&s_lock);
	cmd->result = result;
	cmd->done = 1;
	pthread_cond_signal(&cmd->done_cond);
	pthread_mutex_unlock(&s_lock);
}

static struct emk_command *command_pop(void)
{
	struct emk_command *cmd;

	pthread_mutex_lock(&s_lock);
	cmd = s_cmd_head;
	if (cmd) {
		s_cmd_head = cmd->next;
		if (!s_cmd_head)
			s_cmd_tail = NULL;
		cmd->next = NULL;
	}
	pthread_mutex_unlock(&s_lock);
	return cmd;
}

static void command_run(emk_server *server, emk_stream *stream,
			struct emk_command *cmd)
{
	int rc = EMK_ERR_PARAM;

	if (cmd->type == EMK_COMMAND_RECORD) {
		rc = emk_record_start_file(stream, cmd->u.record.path,
					   EMK_RECORD_MP4,
					   (int)cmd->u.record.back_ms,
					   (int)cmd->u.record.forward_ms,
					   NULL, NULL);
	} else if (cmd->type == EMK_COMMAND_WEBRTC) {
		char *answer = malloc(EMK_ANSWER_CAP);

		if (!answer) {
			rc = EMK_ERR_NOMEM;
		} else {
			rc = emk_webrtc_answer_for_ip(
				server, cmd->u.webrtc.stream,
				cmd->u.webrtc.offer,
				cmd->u.webrtc.candidate_ip,
				answer, EMK_ANSWER_CAP);
			if (rc == EMK_OK)
				cmd->u.webrtc.answer = answer;
			else
				free(answer);
		}
		if (rc != EMK_OK && cmd->u.webrtc.errbuf &&
		    cmd->u.webrtc.errbuf_sz) {
			snprintf(cmd->u.webrtc.errbuf,
				 cmd->u.webrtc.errbuf_sz, "%s",
				 emk_strerror(rc));
		}
	}
	command_complete(cmd, rc == EMK_OK ? 0 : -1);
}

static int copy_latest_frame(unsigned char **local, size_t *local_cap,
			     size_t *len, uint64_t *pts_ms,
			     uint64_t *consumed_gen)
{
	int have = 0;

	pthread_mutex_lock(&s_lock);
	if (s_frame_gen != *consumed_gen && s_frame_len > 0) {
		if (*local_cap < s_frame_len) {
			unsigned char *p = realloc(*local, s_frame_len);

			if (p) {
				*local = p;
				*local_cap = s_frame_len;
			}
		}
		if (*local_cap >= s_frame_len) {
			memcpy(*local, s_frame, s_frame_len);
			*len = s_frame_len;
			*pts_ms = s_frame_pts_ms;
			*consumed_gen = s_frame_gen;
			have = 1;
		}
	}
	pthread_mutex_unlock(&s_lock);
	return have;
}

static void fail_pending_commands(void)
{
	struct emk_command *cmd;

	while ((cmd = command_pop()) != NULL)
		command_complete(cmd, -1);
}

static void *adapter_main(void *opaque)
{
	emk_config cfg;
	emk_server *server;
	emk_stream *stream = NULL;
	unsigned char *frame = NULL;
	size_t frame_cap = 0;
	uint64_t consumed_gen = 0;

	(void)opaque;
	emk_config_init(&cfg);
	cfg.bind_ip = NULL;
	cfg.public_ip = "127.0.0.1";
	cfg.rtsp_port = (uint16_t)g_config.port_info.rtsp_port_no;
	cfg.rtp_port_min = NET_DEFAULT_WEBRTC_PORT;
	cfg.rtp_port_max = NET_DEFAULT_WEBRTC_PORT;
	cfg.max_streams = 1;
	cfg.max_rtsp_clients = 8;
	cfg.max_webrtc_peers = 8;
	cfg.max_pulls = 0;
	cfg.frame_bytes = EMK_FRAME_MAX;
	cfg.gop_bytes = 1024U * 1024U;
	cfg.prerecord_ms = (int)ALARM_RECORD_PRE_ROLL_SEC * 1000;
	cfg.prerecord_max_bytes = EMK_PRERECORD_BYTES;
	cfg.record_duration_ms = 60000;
	cfg.log_level = EMK_LOG_INFO;

	server = emk_server_create(&cfg);
	if (server) {
		emk_server_set_log(server, emk_log_bridge, NULL);
		stream = emk_stream_create(server, EMK_STREAM_NAME);
	}

	pthread_mutex_lock(&s_lock);
	s_start_result = (server && stream) ? 0 : -1;
	s_start_done = 1;
	g_system_status.zlm_ready = s_start_result == 0;
	pthread_cond_broadcast(&s_wake);
	pthread_mutex_unlock(&s_lock);

	if (!server || !stream) {
		emk_server_destroy(server);
		fail_pending_commands();
		return NULL;
	}

	LOGI("[EMK] RTSP on port %d, stream /video/%s",
	     g_config.port_info.rtsp_port_no, EMK_STREAM_NAME);

	while (adapter_running()) {
		struct emk_command *cmd;
		stream_info_t *runtime;
		size_t frame_len = 0;
		uint64_t pts_ms = 0;

		while ((cmd = command_pop()) != NULL)
			command_run(server, stream, cmd);

		if (copy_latest_frame(&frame, &frame_cap, &frame_len, &pts_ms,
				      &consumed_gen)) {
			emk_frame media = {
				.codec = EMK_CODEC_H264,
				.keyframe = 0,
				.pts_ms = (int64_t)pts_ms,
				.data = frame,
				.size = frame_len,
			};
			if (emk_stream_push(stream, &media) != EMK_OK)
				LOGW("[EMK] H264 access unit rejected (%zu bytes)",
				     frame_len);
		}

		runtime = runtime_stream();
		if (runtime)
			runtime->connection_count = emk_stream_viewers(stream);
		g_system_status.streaming =
			runtime && runtime->connection_count > 0;
		if (emk_stream_take_idr_request(stream)) {
			pthread_mutex_lock(&s_lock);
			s_need_idr = 1;
			pthread_mutex_unlock(&s_lock);
		}
		emk_server_poll(server, EMK_POLL_MS);
	}

	fail_pending_commands();
	g_system_status.streaming = 0;
	g_system_status.zlm_ready = 0;
	emk_server_destroy(server);
	free(frame);
	return NULL;
}

static int command_submit(struct emk_command *cmd)
{
	pthread_condattr_t attr;
	int rc;

	memset(&cmd->done_cond, 0, sizeof(cmd->done_cond));
	pthread_condattr_init(&attr);
#if defined(CLOCK_MONOTONIC)
	pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
#endif
	pthread_cond_init(&cmd->done_cond, &attr);
	pthread_condattr_destroy(&attr);

	pthread_mutex_lock(&s_lock);
	if (!s_started || !s_running) {
		pthread_mutex_unlock(&s_lock);
		pthread_cond_destroy(&cmd->done_cond);
		return -1;
	}
	cmd->next = NULL;
	cmd->done = 0;
	if (s_cmd_tail)
		s_cmd_tail->next = cmd;
	else
		s_cmd_head = cmd;
	s_cmd_tail = cmd;
	pthread_cond_signal(&s_wake);
	while (!cmd->done)
		pthread_cond_wait(&cmd->done_cond, &s_lock);
	rc = cmd->result;
	pthread_mutex_unlock(&s_lock);
	pthread_cond_destroy(&cmd->done_cond);
	return rc;
}

int emk_adapter_start(void)
{
	if (s_started)
		return 0;

	pthread_mutex_lock(&s_lock);
	s_running = 1;
	s_start_done = 0;
	s_start_result = -1;
	pthread_mutex_unlock(&s_lock);
	if (pthread_create(&s_thread, NULL, adapter_main, NULL) != 0) {
		pthread_mutex_lock(&s_lock);
		s_running = 0;
		pthread_mutex_unlock(&s_lock);
		return -1;
	}

	pthread_mutex_lock(&s_lock);
	while (!s_start_done)
		pthread_cond_wait(&s_wake, &s_lock);
	if (s_start_result == 0)
		s_started = 1;
	pthread_mutex_unlock(&s_lock);
	if (!s_started) {
		pthread_join(s_thread, NULL);
		return -1;
	}
	return 0;
}

void emk_adapter_stop(void)
{
	if (!s_started)
		return;
	pthread_mutex_lock(&s_lock);
	s_running = 0;
	pthread_cond_broadcast(&s_wake);
	pthread_mutex_unlock(&s_lock);
	pthread_join(s_thread, NULL);

	pthread_mutex_lock(&s_lock);
	s_started = 0;
	free(s_frame);
	s_frame = NULL;
	s_frame_cap = 0;
	s_frame_len = 0;
	s_frame_gen = 0;
	s_need_idr = 0;
	pthread_mutex_unlock(&s_lock);
}

void emk_adapter_push_h264(const void *data, size_t len, uint64_t pts_ms)
{
	unsigned char *p;

	if (!data || len == 0 || len > EMK_FRAME_MAX)
		return;
	pthread_mutex_lock(&s_lock);
	if (!s_started || !s_running) {
		pthread_mutex_unlock(&s_lock);
		return;
	}
	if (s_frame_cap < len) {
		p = realloc(s_frame, len);
		if (!p) {
			pthread_mutex_unlock(&s_lock);
			return;
		}
		s_frame = p;
		s_frame_cap = len;
	}
	memcpy(s_frame, data, len);
	s_frame_len = len;
	s_frame_pts_ms = pts_ms;
	s_frame_gen++;
	pthread_mutex_unlock(&s_lock);
}

int emk_adapter_take_idr_request(void)
{
	int requested;

	pthread_mutex_lock(&s_lock);
	requested = s_need_idr;
	s_need_idr = 0;
	pthread_mutex_unlock(&s_lock);
	return requested;
}

int emk_adapter_record(const char *path, unsigned int back_ms,
		       unsigned int forward_ms)
{
	struct emk_command cmd;

	if (!path || !path[0] || !forward_ms)
		return -1;
	memset(&cmd, 0, sizeof(cmd));
	cmd.type = EMK_COMMAND_RECORD;
	cmd.u.record.path = path;
	cmd.u.record.back_ms = back_ms;
	cmd.u.record.forward_ms = forward_ms;
	return command_submit(&cmd);
}

int emk_adapter_webrtc_answer(const char *offer, const char *stream,
			      const char *candidate_ip, char **out_answer,
			      char *errbuf, size_t errbuf_sz)
{
	struct emk_command cmd;
	int rc;

	if (out_answer)
		*out_answer = NULL;
	if (errbuf && errbuf_sz)
		errbuf[0] = 0;
	if (!offer || !offer[0] || !stream || !stream[0] || !out_answer)
		return -1;
	memset(&cmd, 0, sizeof(cmd));
	cmd.type = EMK_COMMAND_WEBRTC;
	cmd.u.webrtc.offer = offer;
	cmd.u.webrtc.stream = stream;
	cmd.u.webrtc.candidate_ip = candidate_ip;
	cmd.u.webrtc.errbuf = errbuf;
	cmd.u.webrtc.errbuf_sz = errbuf_sz;
	rc = command_submit(&cmd);
	if (rc == 0)
		*out_answer = cmd.u.webrtc.answer;
	return rc;
}
