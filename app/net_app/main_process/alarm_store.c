#include "alarm_store.h"

#include "libs/file/file_util.h"
#include "libs/log/log.h"
#include "libs/storage/sd_card.h"
#include "libs/time/time_util.h"
#include "libs/unit/unit_convert.h"

#include <stdio.h>
#include <string.h>

#define ALARM_RECYCLE_MAX_ROUNDS 256

static const alarm_trigger_t *alarm_trigger_of(int type)
{
	int index = net_alarm_type_index(type);

	return index >= 0 ? &g_config.alarm_triggers[index] : NULL;
}

static void format_info(const alarm_event_t *event, char *out, size_t out_size)
{
	if (!event || !out || out_size == 0)
		return;
	out[0] = '\0';
	switch (event->type) {
	case NET_ALARM_INTRUSION:
		snprintf(out, out_size,
			 "{\"timestamp_us\":%llu,\"dev_info\":{"
			 "\"ip\":\"%s\",\"port_no\":%u,\"channel_id\":%u},"
			 "\"motion_level\":%d,\"message\":\"%s\"}",
			 (unsigned long long)event->timestamp_us, g_dev_info.ip,
			 (unsigned)g_dev_info.port_no, g_dev_info.channel_id,
			 event->motion_level, event->message);
		break;
	case NET_ALARM_HIGH_TEMP:
		snprintf(out, out_size,
			 "{\"timestamp_us\":%llu,\"dev_info\":{"
			 "\"ip\":\"%s\",\"port_no\":%u,\"channel_id\":%u},"
			 "\"temperature\":%.1f,\"threshold\":%.1f,"
			 "\"message\":\"%s\"}",
			 (unsigned long long)event->timestamp_us, g_dev_info.ip,
			 (unsigned)g_dev_info.port_no, g_dev_info.channel_id,
			 unit_round1f(event->temperature),
			 unit_round1f(event->threshold), event->message);
		break;
	case NET_ALARM_TEMP_DETECT:
		snprintf(out, out_size,
			 "{\"timestamp_us\":%llu,\"dev_info\":{"
			 "\"ip\":\"%s\",\"port_no\":%u,\"channel_id\":%u},"
			 "\"temperature\":%.1f,\"baseline\":%.1f,"
			 "\"slope\":%.6f,\"message\":\"%s\"}",
			 (unsigned long long)event->timestamp_us, g_dev_info.ip,
			 (unsigned)g_dev_info.port_no, g_dev_info.channel_id,
			 unit_round1f(event->temperature),
			 unit_round1f(event->baseline), event->slope,
			 event->message);
		break;
	default:
		snprintf(out, out_size,
			 "{\"timestamp_us\":%llu,\"dev_info\":{"
			 "\"ip\":\"%s\",\"port_no\":%u,\"channel_id\":%u},"
			 "\"message\":\"%s\"}",
			 (unsigned long long)event->timestamp_us, g_dev_info.ip,
			 (unsigned)g_dev_info.port_no, g_dev_info.channel_id,
			 event->message);
		break;
	}
}

int alarm_store_recycle_oldest(const char *keep_path)
{
	char path[256];
	int rc;

	if (!g_config.storage.recycling)
		return -1;
	if (g_config.storage.attr == NET_STORAGE_ATTR_READONLY)
		return -1;
	if (!sd_card_mounted() || !sd_card_writable())
		return -1;
	rc = sd_card_recycle_oldest(keep_path, path, sizeof(path));
	if (rc != 0)
		return rc;
	if (path[0] && db_context_delete_alarms_by_path_prefix(path) != 0)
		LOGW("alarm store: recycle db cleanup failed %s", path);
	sd_card_refresh_ready();
	return 0;
}

void alarm_store_recycle_if_needed(const char *keep_path)
{
	int i;

	if (g_config.storage.attr == NET_STORAGE_ATTR_READONLY)
		return;
	if (!sd_card_mounted() || !sd_card_writable())
		return;
	if (g_config.storage.recycling) {
		for (i = 0; i < ALARM_RECYCLE_MAX_ROUNDS &&
			    !sd_card_enough_space();
		     ++i) {
			if (alarm_store_recycle_oldest(keep_path) != 0)
				break;
		}
	}
	if (!sd_card_enough_space())
		sd_card_refresh_ready();
}

static int plan_paths(alarm_event_t *event)
{
	const alarm_trigger_t *trigger;
	char date[16];
	char dir[NET_LEN_128];
	uint64_t us;

	if (!event || event->id <= 0)
		return -1;
	alarm_store_recycle_if_needed(NULL);
	if (!net_record_dir_ready())
		return 0;
	/* Holds the card until persist_files releases it. */
	if (net_storage_gate(NET_STORAGE_GATE_CLAIM, 0) != 0)
		return 0;
	us = event->timestamp_us ? event->timestamp_us : time_now_us();
	if (time_format_local_us(us, "%Y%m%d", date, sizeof(date)) < 0) {
		net_storage_gate(NET_STORAGE_GATE_RELEASE, 0);
		return -1;
	}
	if (snprintf(dir, sizeof(dir), "%s/%s/%s/%lld", NET_ALARM_RECORD_DIR,
		     date, net_alarm_type_dir(event->type),
		     (long long)event->id) >= (int)sizeof(dir)) {
		net_storage_gate(NET_STORAGE_GATE_RELEASE, 0);
		return -1;
	}
	file_mkdir_p(dir);
	if (!file_exists(dir) && g_config.storage.recycling &&
	    alarm_store_recycle_oldest(NULL) == 0)
		file_mkdir_p(dir);
	if (!file_exists(dir)) {
		net_storage_gate(NET_STORAGE_GATE_RELEASE, 0);
		LOGW("alarm store: mkdir failed %s", dir);
		return -1;
	}
	snprintf(event->snapshot_path, sizeof(event->snapshot_path),
		 "%s/snapshot.jpg", dir);
	snprintf(event->data_path, sizeof(event->data_path), "%s/data.json",
		 dir);
	trigger = alarm_trigger_of(event->type);
	if (trigger && trigger->trigger_record_enabled)
		snprintf(event->video_path, sizeof(event->video_path),
			 "%s/record.mp4", dir);
	else
		event->video_path[0] = '\0';
	return 0;
}

static void event_to_row(const alarm_event_t *event, alarm_db_t *row)
{
	memset(row, 0, sizeof(*row));
	row->id = event->id;
	row->channel = NET_ALARM_CHANNEL_ID;
	row->time_stamp_us = (int64_t)event->timestamp_us;
	row->type = event->type;
	snprintf(row->snapshot_path, sizeof(row->snapshot_path), "%s",
		 event->snapshot_path);
	snprintf(row->record_path, sizeof(row->record_path), "%s",
		 event->video_path);
	snprintf(row->data_path, sizeof(row->data_path), "%s",
		 event->data_path);
	format_info(event, row->info, sizeof(row->info));
}

int alarm_store_init(void)
{
	if (!db_context_is_ready())
		return -1;
	alarm_store_recycle_if_needed(NULL);
	LOGI("alarm store ready");
	return 0;
}

int alarm_store_insert(alarm_event_t *event)
{
	alarm_db_t row;

	if (!event)
		return -1;
	event->id = 0;
	event->snapshot_path[0] = '\0';
	event->data_path[0] = '\0';
	event->video_path[0] = '\0';
	event_to_row(event, &row);
	if (db_context_insert(&db_set_alarm, &row) != 0 || row.id <= 0) {
		LOGW("alarm store: insert failed type=%d", event->type);
		return -1;
	}
	event->id = row.id;
	if (plan_paths(event) == 0 &&
	    (event->snapshot_path[0] || event->data_path[0] ||
	     event->video_path[0])) {
		event_to_row(event, &row);
		if (db_context_update(&db_set_alarm, &row) != 0)
			LOGW("alarm store: path update failed id=%lld",
			     (long long)event->id);
	}
	return 0;
}
