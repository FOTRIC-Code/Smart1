#include "http_api_common.h"

#include "libs/log/log.h"
#include "libs/storage/sd_card.h"
#include "libs/unit/unit_convert.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static pthread_mutex_t s_fmt_lock = PTHREAD_MUTEX_INITIALIZER;
static int s_fmt_disk = -1;
static int s_fmt_progress;
static int s_fmt_status = NET_STORAGE_FORMAT_FINISHED;
static int s_fmt_running;

static char *storage_ok_empty(void)
{
	return create_response(EC_OK, "OK", json_create_object());
}

static void json_set_i64(json_t json, const char *key, long long val)
{
	char text[32];

	if (!json || !key)
		return;
	snprintf(text, sizeof(text), "%lld", val);
	cJSON_AddRawToObject(json, key, text);
}

static void fill_storage_info_dto(storage_info_dto *dto)
{
	const storage_volume_cfg *vol = config_get_storage_volume();

	memset(dto, 0, sizeof(*dto));
	dto->id = NET_STORAGE_VOLUME_ID;
	if (vol) {
		snprintf(dto->name, sizeof(dto->name), "%s",
			 vol->name[0] ? vol->name : "sd0");
		dto->attr = (vol->attr == NET_STORAGE_ATTR_READONLY)
				    ? NET_STORAGE_ATTR_READONLY
				    : NET_STORAGE_ATTR_RW;
		dto->recycling = vol->recycling ? 1 : 0;
	} else {
		snprintf(dto->name, sizeof(dto->name), "sd0");
		dto->recycling = 1;
	}
	if (sd_card_format_error_present()) {
		dto->status = NET_STORAGE_STATUS_ERROR;
		if (sd_card_mounted()) {
			if (sd_card_space_mb(&dto->capacity_mb, &dto->free_mb) !=
			    0)
				sd_card_capacity_mb(&dto->capacity_mb);
		} else {
			dto->free_mb = 0;
			sd_card_capacity_mb(&dto->capacity_mb);
		}
	} else if (sd_card_mounted()) {
		int want_rw = !vol || vol->attr != NET_STORAGE_ATTR_READONLY;

		if (want_rw && (sd_card_mounted_ro() || !sd_card_writable()))
			dto->status = NET_STORAGE_STATUS_ERROR;
		else
			dto->status = NET_STORAGE_STATUS_NORMAL;
		if (sd_card_space_mb(&dto->capacity_mb, &dto->free_mb) != 0)
			sd_card_capacity_mb(&dto->capacity_mb);
	} else {
		dto->status = NET_STORAGE_STATUS_UNFORMATTED;
		dto->free_mb = 0;
		sd_card_capacity_mb(&dto->capacity_mb);
	}
}

char *handle_storage_info_get(void)
{
	storage_info_dto dto;
	json_t arr;

	if (!sd_card_present())
		return create_response(EC_OK, "OK", json_create_array());

	fill_storage_info_dto(&dto);
	arr = cfg_array_to_json(&dto, 1, sizeof(dto), storage_info_dto_fields,
				storage_info_dto_fc);
	if (!arr)
		return create_error(EC_MEMORY, "Failed to build storage list");
	return create_response(EC_OK, "OK", arr);
}

char *handle_storage_info_put(int id, const char *body, int len)
{
	storage_volume_put_dto dto;
	storage_volume_cfg updated;
	storage_volume_cfg *cur;

	if (id != NET_STORAGE_VOLUME_ID)
		return create_error(EC_INVALID_PARAM, "Unknown storage volume");
	cur = config_get_storage_volume();
	if (!cur)
		return create_error(EC_FAIL, "Config unavailable");
	storage_volume_to_put_dto(cur, &dto);
	if (parse_body_to_dto(body, len, &dto, storage_volume_put_dto_fields,
			      storage_volume_put_dto_fc) != 0 ||
	    !storage_volume_put_dto_is_valid(&dto))
		return create_error(EC_INVALID_PARAM, "Invalid request body");
	storage_volume_from_put_dto(&dto, &updated);
	if (config_set_storage_volume(&updated) != 0)
		return create_error(EC_FAIL, "Failed to save");
	if (updated.attr == NET_STORAGE_ATTR_READONLY) {
		if (sd_card_mount_ro() != 0)
			LOGW("storage mount read-only failed");
	} else if (sd_card_mount_rw() != 0) {
		LOGW("storage mount read-write failed");
	}
	return storage_ok_empty();
}

static int query_u64(const char *query, const char *key, uint64_t *out)
{
	size_t key_len;
	const char *p;

	if (!key || !out)
		return -1;
	*out = 0;
	if (!query || !query[0])
		return 0;
	key_len = strlen(key);
	p = query;
	while (p && p[0]) {
		const char *amp;
		int at_start = (p == query || p[-1] == '&');

		if (at_start && strncmp(p, key, key_len) == 0 &&
		    p[key_len] == '=') {
			char *end = NULL;

			errno = 0;
			*out = strtoull(p + key_len + 1, &end, 10);
			if (errno == ERANGE || end == p + key_len + 1)
				return -1;
			return 0;
		}
		amp = strchr(p, '&');
		p = amp ? amp + 1 : NULL;
	}
	return 0;
}

static void round_alarm_field(json_t info, const char *key)
{
	cJSON *item = cJSON_GetObjectItemCaseSensitive(info, key);

	if (item && cJSON_IsNumber(item))
		json_set_float(info, key, unit_round1f((float)item->valuedouble));
}

static json_t alarm_info_from_text(const char *text)
{
	cJSON *parsed;

	if (!text || !text[0])
		return json_create_object();
	parsed = cJSON_Parse(text);
	if (parsed && cJSON_IsObject(parsed)) {
		round_alarm_field(parsed, "temperature");
		round_alarm_field(parsed, "threshold");
		round_alarm_field(parsed, "baseline");
		return parsed;
	}
	cJSON_Delete(parsed);
	return json_create_object();
}

typedef struct {
	json_t datas;
	int count;
} alarm_json_ctx_t;

static int on_alarm_entity(void *user, const alarm_db_t *row)
{
	alarm_json_ctx_t *ctx = user;
	json_t item;
	json_t info;

	if (!ctx || !ctx->datas || !row)
		return -1;
	item = json_create_object();
	if (!item)
		return -1;
	json_set_i64(item, "alarm_id", row->id);
	json_set_i64(item, "channel_id", row->channel);
	json_set_i64(item, "timestamp_us", row->time_stamp_us);
	json_set_int(item, "alarm_type", (int)row->type);
	info = alarm_info_from_text(row->info);
	cJSON_AddItemToObject(item, "alarm_info",
			      info ? info : json_create_object());
	json_set_string(item, "record_path", row->record_path);
	json_set_string(item, "snapshot_path", row->snapshot_path);
	json_set_string(item, "data_path", row->data_path);
	json_array_add_item(ctx->datas, item);
	ctx->count++;
	return 0;
}

char *handle_storage_alarm_datas_get(const char *query)
{
	alarm_db_query_t q;
	alarm_json_ctx_t ctx;
	json_t data;
	uint64_t alarm_type = 0;
	uint64_t channel_id = 0;
	uint64_t page_no = 0;
	uint64_t page_size = 0;
	uint64_t start_us = 0;
	uint64_t stop_us = 0;
	int64_t total = 0;

	memset(&q, 0, sizeof(q));
	if (query_u64(query, "alarm_type", &alarm_type) != 0 ||
	    query_u64(query, "channel_id", &channel_id) != 0 ||
	    query_u64(query, "start_timestamp_us", &start_us) != 0 ||
	    query_u64(query, "stop_timestamp_us", &stop_us) != 0 ||
	    query_u64(query, "page_no", &page_no) != 0 ||
	    query_u64(query, "page_size", &page_size) != 0)
		return create_error(EC_INVALID_PARAM, "Invalid query");
	q.alarm_type = (uint32_t)alarm_type;
	q.channel_id = (uint32_t)channel_id;
	q.start_us = start_us;
	q.stop_us = stop_us;
	q.page_no = (uint32_t)page_no;
	q.page_size = (uint32_t)page_size;
	if (q.page_size > NET_STORAGE_ALARM_PAGE_MAX)
		q.page_size = NET_STORAGE_ALARM_PAGE_MAX;

	memset(&ctx, 0, sizeof(ctx));
	ctx.datas = json_create_array();
	if (!ctx.datas)
		return create_error(EC_MEMORY, "Failed to build alarm list");
	if (db_context_query_alarms(&q, q.page_size ? on_alarm_entity : NULL,
				    &ctx, &total) != 0) {
		json_free(ctx.datas);
		return create_error(EC_FAIL, "Failed to query alarm data");
	}

	data = json_create_object();
	if (!data) {
		json_free(ctx.datas);
		return create_error(EC_MEMORY, "Failed to build alarm list");
	}
	json_set_i64(data, "total", total);
	json_set_int(data, "page_no", (int)page_no);
	json_set_int(data, "count", ctx.count);
	cJSON_AddItemToObject(data, "datas", ctx.datas);
	return create_response(EC_OK, "OK", data);
}

static void format_state_get(int *disk, int *progress, int *status)
{
	pthread_mutex_lock(&s_fmt_lock);
	if (disk)
		*disk = s_fmt_disk;
	if (progress)
		*progress = s_fmt_progress;
	if (status)
		*status = s_fmt_status;
	pthread_mutex_unlock(&s_fmt_lock);
}

static void format_state_set(int disk, int progress, int status)
{
	pthread_mutex_lock(&s_fmt_lock);
	s_fmt_disk = disk;
	s_fmt_progress = progress;
	s_fmt_status = status;
	pthread_mutex_unlock(&s_fmt_lock);
}

#define FORMAT_WRITER_WAIT_MS 75000

static void *format_thread(void *opaque)
{
	int disk = (int)(intptr_t)opaque;

	format_state_set(disk, 0, NET_STORAGE_FORMAT_IN_PROGRESS);
	if (net_storage_gate(NET_STORAGE_GATE_WAIT, FORMAT_WRITER_WAIT_MS) != 0) {
		LOGW("storage format still waiting for a writer");
		format_state_set(disk, 0, NET_STORAGE_FORMAT_ERROR);
		net_storage_gate(NET_STORAGE_GATE_END, 0);
		pthread_mutex_lock(&s_fmt_lock);
		s_fmt_running = 0;
		pthread_mutex_unlock(&s_fmt_lock);
		return NULL;
	}
	format_state_set(disk, 20, NET_STORAGE_FORMAT_IN_PROGRESS);
	if (sd_card_format() != 0) {
		format_state_set(disk, 20, NET_STORAGE_FORMAT_ERROR);
		net_storage_gate(NET_STORAGE_GATE_END, 0);
		pthread_mutex_lock(&s_fmt_lock);
		s_fmt_running = 0;
		pthread_mutex_unlock(&s_fmt_lock);
		return NULL;
	}
	if (db_context_delete_all(&db_set_alarm) != 0)
		LOGW("storage format: sqlite alarm cleanup failed");
	else
		LOGI("storage format: sqlite alarm rows cleared");
	format_state_set(disk, 100, NET_STORAGE_FORMAT_FINISHED);
	net_storage_gate(NET_STORAGE_GATE_END, 0);
	pthread_mutex_lock(&s_fmt_lock);
	s_fmt_running = 0;
	pthread_mutex_unlock(&s_fmt_lock);
	LOGI("storage format finished disk=%d", disk);
	return NULL;
}

char *handle_storage_format_get(void)
{
	storage_format_dto dto;

	memset(&dto, 0, sizeof(dto));
	format_state_get(&dto.disk_number, &dto.progress, &dto.status);
	return create_response(EC_OK, "OK",
			       cfg_to_json(&dto, storage_format_dto_fields,
					   storage_format_dto_fc));
}

char *handle_storage_format_post(const char *body, int len)
{
	storage_format_req_dto dto;
	storage_volume_cfg *vol;
	pthread_t thread;
	int running;
	int disk;

	memset(&dto, 0, sizeof(dto));
	if (parse_body_to_dto(body, len, &dto, storage_format_req_dto_fields,
			      storage_format_req_dto_fc) != 0 ||
	    !storage_format_req_dto_is_valid(&dto))
		return create_error(EC_INVALID_PARAM, "Invalid request body");
	if (!sd_card_present())
		return create_error(EC_NOT_SUPPORTED, "Storage unavailable");

	vol = config_get_storage_volume();
	if (dto.disk_number == NET_STORAGE_VOLUME_ID && vol &&
	    vol->attr == NET_STORAGE_ATTR_READONLY)
		return create_error(EC_NOT_SUPPORTED,
				    "Read-only volume cannot be formatted");
	if (dto.disk_number == NET_STORAGE_FORMAT_ALL && vol &&
	    vol->attr == NET_STORAGE_ATTR_READONLY)
		return storage_ok_empty();

	pthread_mutex_lock(&s_fmt_lock);
	running = s_fmt_running;
	pthread_mutex_unlock(&s_fmt_lock);
	if (running)
		return storage_ok_empty();

	disk = NET_STORAGE_VOLUME_ID;
	net_storage_gate(NET_STORAGE_GATE_BEGIN, 0);
	pthread_mutex_lock(&s_fmt_lock);
	s_fmt_running = 1;
	s_fmt_disk = disk;
	s_fmt_progress = 0;
	s_fmt_status = NET_STORAGE_FORMAT_IN_PROGRESS;
	pthread_mutex_unlock(&s_fmt_lock);
	if (pthread_create(&thread, NULL, format_thread,
			   (void *)(intptr_t)disk) != 0) {
		format_state_set(-1, 0, NET_STORAGE_FORMAT_ERROR);
		net_storage_gate(NET_STORAGE_GATE_END, 0);
		pthread_mutex_lock(&s_fmt_lock);
		s_fmt_running = 0;
		pthread_mutex_unlock(&s_fmt_lock);
		return create_error(EC_FAIL, "Failed to start format");
	}
	pthread_detach(thread);
	return storage_ok_empty();
}
