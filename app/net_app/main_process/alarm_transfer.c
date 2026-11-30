#include "alarm_transfer.h"

#include "thermal/thermal_data_provider.h"
#include "libs/ftp/ftp_client.h"
#include "libs/http/http_json_post.h"
#include "libs/log/log.h"
#include "libs/time/time_util.h"
#include "libs/unit/unit_convert.h"
#include "net_common/net_common.h"

#include <curl/curl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int alarm_transfer_init(void)
{
	return curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK ? 0 : -1;
}

void alarm_transfer_uninit(void)
{
	curl_global_cleanup();
}

static void make_ftp_config(const ftp_info_t *source,
			    ftp_conn_cfg_t *target)
{
	memset(target, 0, sizeof(*target));
	snprintf(target->ip, sizeof(target->ip), "%s", source->ip);
	target->port = source->port_no;
	snprintf(target->user, sizeof(target->user), "%s",
		 source->user_name);
	snprintf(target->pwd, sizeof(target->pwd), "%s", source->pwd);
	target->use_ssl = source->use_ssl;
	target->enable_annoy = source->enable_annoy;
}

static void expand_remote_path(const ftp_info_t *config,
			       const alarm_event_t *event, char *out,
			       size_t out_size)
{
	char stamp[32];
	char stamp_ms[32];
	char template_path[NET_LEN_128];
	char *token;
	uint64_t us = event && event->timestamp_us ? event->timestamp_us :
						     time_now_us();

	if (time_format_local_us(us, TIME_FMT_COMPACT, stamp,
				 sizeof(stamp)) < 0)
		stamp[0] = '\0';
	snprintf(stamp_ms, sizeof(stamp_ms), "%s%03u", stamp,
		 time_millis_of_us(us));
	snprintf(template_path, sizeof(template_path), "%s",
		 config->path_template[0] ? config->path_template : "alarm.jpg");
	token = strstr(template_path, "{yyyyMMddHHmmssfff}");
	if (!token)
		token = strstr(template_path, "{yyyyMMddHHmmss}");
	if (token) {
		char suffix[NET_LEN_128];
		size_t token_len =
			strncmp(token, "{yyyyMMddHHmmssfff}", 19) == 0 ? 19 :
									 16;

		snprintf(suffix, sizeof(suffix), "%s", token + token_len);
		*token = '\0';
		snprintf(out, out_size, "%s%s%s", template_path,
			 token_len == 19 ? stamp_ms : stamp, suffix);
	} else {
		snprintf(out, out_size, "%s", template_path);
	}
}

int alarm_ftp_upload_buffer(const alarm_event_t *event, const void *data,
			    size_t len)
{
	const ftp_info_t *config = &g_config.ftp_info;
	ftp_conn_cfg_t ftp;
	char remote_path[NET_LEN_128];

	if (!event || !config->ip[0] || !data || len == 0)
		return -1;
	expand_remote_path(config, event, remote_path, sizeof(remote_path));
	make_ftp_config(config, &ftp);
	return ftp_upload_buffer(&ftp, data, len, remote_path);
}

int alarm_ftp_upload(const alarm_event_t *event)
{
	thermal_snapshot_t snapshot = { 0 };
	int result;

	if (thermal_provider_capture_jpeg(&snapshot) != 0) {
		LOGE("alarm FTP snapshot unavailable");
		return -1;
	}
	result = alarm_ftp_upload_buffer(event, snapshot.data, snapshot.size);
	thermal_provider_release_snapshot(&snapshot);
	return result;
}

static void json_escape(char *dst, size_t dst_size, const char *src)
{
	size_t used = 0;

	if (!dst || dst_size == 0)
		return;
	if (!src)
		src = "";
	while (*src) {
		unsigned char ch = (unsigned char)*src++;
		int extra = (ch == '"' || ch == '\\') ? 1 : 0;

		if (ch < 0x20)
			continue;
		if (used + (size_t)extra + 1 >= dst_size)
			break;
		if (extra)
			dst[used++] = '\\';
		dst[used++] = (char)ch;
	}
	dst[used] = '\0';
}

static int webhook_post_all(const char *body)
{
	int i;
	int count;
	int attempted = 0;
	int failed = 0;

	if (!body)
		return -1;
	count = g_config.webhook_count;
	if (count <= 0)
		return -1;
	if (count > NET_MAX_WEBHOOKS)
		count = NET_MAX_WEBHOOKS;
	for (i = 0; i < count; i++) {
		const char *url = g_config.webhooks[i].url;

		if (!url[0])
			continue;
		attempted++;
		if (http_json_post(url, body) != 0) {
			LOGE("alarm_webhook: POST failed url='%s'", url);
			failed++;
			continue;
		}
		LOGI("alarm_webhook: POST ok url='%s'", url);
	}
	return attempted > 0 && failed == 0 ? 0 : -1;
}

static int format_alarm_info(char *info, size_t info_size,
			     const alarm_event_t *event)
{
	char message_json[ALARM_EVENT_MESSAGE_MAX * 2];
	char ip_json[NET_LEN_64 * 2];
	unsigned long long timestamp_us;
	unsigned port_no;
	unsigned channel_id;
	int written = -1;

	json_escape(message_json, sizeof(message_json), event->message);
	json_escape(ip_json, sizeof(ip_json), g_dev_info.ip);
	timestamp_us = event->timestamp_us;
	port_no = g_dev_info.port_no;
	channel_id = g_dev_info.channel_id;
	switch (event->type) {
	case NET_ALARM_INTRUSION:
		written = snprintf(info, info_size,
				   "{\"timestamp_us\":%llu,\"dev_info\":{"
				   "\"ip\":\"%s\",\"port_no\":%u,"
				   "\"channel_id\":%u},\"motion_level\":%d,"
				   "\"message\":\"%s\"}",
				   timestamp_us, ip_json, port_no, channel_id,
				   event->motion_level, message_json);
		break;
	case NET_ALARM_HIGH_TEMP:
		written = snprintf(info, info_size,
				   "{\"timestamp_us\":%llu,\"dev_info\":{"
				   "\"ip\":\"%s\",\"port_no\":%u,"
				   "\"channel_id\":%u},\"temperature\":%.1f,"
				   "\"threshold\":%.1f,\"message\":\"%s\"}",
				   timestamp_us, ip_json, port_no, channel_id,
				   unit_round1f(event->temperature),
				   unit_round1f(event->threshold),
				   message_json);
		break;
	case NET_ALARM_TEMP_DETECT:
		written = snprintf(info, info_size,
				   "{\"timestamp_us\":%llu,\"dev_info\":{"
				   "\"ip\":\"%s\",\"port_no\":%u,"
				   "\"channel_id\":%u},\"temperature\":%.1f,"
				   "\"baseline\":%.1f,\"slope\":%.6f,"
				   "\"message\":\"%s\"}",
				   timestamp_us, ip_json, port_no, channel_id,
				   unit_round1f(event->temperature),
				   unit_round1f(event->baseline),
				   event->slope, message_json);
		break;
	default:
		return -1;
	}
	return written > 0 && (size_t)written < info_size ? 0 : -1;
}

static int format_alarm_payload(char *body, size_t body_size,
				const alarm_event_t *event)
{
	char info[DB_ALARM_INFO_MAX];
	char serial_json[NET_LEN_64 * 2];
	char name_json[NET_LEN_128 * 2];
	char ip_json[NET_LEN_64 * 2];
	uint32_t alarm_id;
	int written;

	if (event->id < 0 || (uint64_t)event->id > UINT32_MAX)
		return -1;
	if (format_alarm_info(info, sizeof(info), event) != 0)
		return -1;
	alarm_id = (uint32_t)event->id;
	json_escape(serial_json, sizeof(serial_json),
		    g_config.hsi_info.serial_no);
	json_escape(name_json, sizeof(name_json), g_config.hsi_info.name);
	json_escape(ip_json, sizeof(ip_json), g_dev_info.ip);
	written = snprintf(body, body_size,
			   "{\"type\":%d,\"alarmer\":{"
			   "\"serial_no\":\"%s\",\"device_name\":\"%s\","
			   "\"link_port\":%u,\"device_ip\":\"%s\"},"
			   "\"alarm_info\":%s,\"alarm_id\":%u}",
			   event->type, serial_json, name_json,
			   (unsigned)g_dev_info.port_no, ip_json, info,
			   alarm_id);
	return written > 0 && (size_t)written < body_size ? 0 : -1;
}

int alarm_webhook_post(const alarm_event_t *event)
{
	char body[2048];

	if (!event || format_alarm_payload(body, sizeof(body), event) != 0)
		return -1;
	return webhook_post_all(body);
}

static void removed_webhook_drop(int index)
{
	int count = g_config.removed_webhook_count;

	if (index < 0 || index >= count || count > NET_MAX_WEBHOOKS)
		return;
	if (index + 1 < count)
		memmove(&g_config.removed_webhook[index],
			&g_config.removed_webhook[index + 1],
			sizeof(g_config.removed_webhook[0]) *
				(size_t)(count - index - 1));
	count--;
	memset(&g_config.removed_webhook[count], 0,
	       sizeof(g_config.removed_webhook[0]));
	g_config.removed_webhook_count = count;
}

int alarm_webhook_post_removed(void)
{
	char device_id[NET_LEN_64];
	char serial_no[NET_LEN_32];
	char body[512];
	int result = 0;

	json_escape(device_id, sizeof(device_id), g_config.hsi_info.id);
	json_escape(serial_no, sizeof(serial_no), g_config.hsi_info.serial_no);
	snprintf(body, sizeof(body),
		 "{\"event\":\"webhook.removed\",\"reason\":\"replaced\","
		 "\"device_id\":\"%s\",\"serial_no\":\"%s\"}",
		 device_id, serial_no);
	while (g_config.removed_webhook_count > 0) {
		char url[sizeof(g_config.removed_webhook[0].url)];
		int posted;

		if (g_config.removed_webhook_count > NET_MAX_WEBHOOKS)
			g_config.removed_webhook_count = NET_MAX_WEBHOOKS;
		if (!g_config.removed_webhook[0].url[0]) {
			removed_webhook_drop(0);
			continue;
		}
		snprintf(url, sizeof(url), "%s", g_config.removed_webhook[0].url);
		posted = http_json_post(url, body);
		removed_webhook_drop(0);
		if (posted != 0) {
			LOGE("webhook: removed notice failed url='%s'", url);
			result = -1;
			continue;
		}
		LOGI("webhook: removed notice ok url='%s'", url);
	}
	return result;
}

