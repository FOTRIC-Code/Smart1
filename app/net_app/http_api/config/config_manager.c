#include "config_manager.h"

#include "config_defaults.h"
#include "libs/file/file_util.h"
#include "libs/json/json_bind.h"
#include "libs/json/json_util.h"
#include "libs/log/log.h"
#include "libs/network/network_manager.h"
#include "libs/sqlite/sqlite_db.h"
#include "libs/rtc/rtc_util.h"
#include "libs/storage/sd_card.h"
#include "libs/time/time_util.h"
#include "main_process/main_process.h"
#include "thermal/thermal_data_provider.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	hsi_info_cfg hsi_info;
	recipe_info_cfg recipe_info;
	time_info_cfg time_info;
	ntp_info_cfg ntp_server;
	port_info_cfg port_info;
	network_info_cfg networks[NET_MAX_NETWORKS];
	int network_count;
	seal_param_cfg seal_param;
	intrusion_alarm_cfg intrusion_alarm;
	high_temp_alarm_cfg high_temp_alarm;
	temp_detect_alarm_cfg temp_detect_alarm;
	alarm_trigger_cfg alarm_triggers[NET_PARKIA_ALARM_TYPE_COUNT];
	alarm_schedule_cfg alarm_schedules[NET_PARKIA_ALARM_TYPE_COUNT];
	ftp_info_cfg ftp_info;
	webhook_info_cfg webhooks[NET_MAX_WEBHOOKS];
	int webhook_count;
	thermal_settings_cfg thermal;
	image_settings_cfg image;
	storage_volume_cfg storage;
	log_cfg log_config;
} app_config_t;

static app_config_t config_app;
static pthread_mutex_t config_lock = PTHREAD_MUTEX_INITIALIZER;

typedef struct {
	int record_duration_sec;
} legacy_record_config_cfg;

static void alarm_schedule_cfg_set_default(alarm_schedule_cfg *cfg)
{
	int i;

	if (!cfg)
		return;
	memset(cfg, 0, sizeof(*cfg));
	cfg->day_count = NET_WEEKDAY_COUNT;
	for (i = 0; i < NET_WEEKDAY_COUNT; ++i) {
		cfg->days[i].weekday =
			(net_enum_weekday_t)(NET_WEEKDAY_MONDAY + i);
		cfg->days[i].period_count = 0;
	}
}

static void alarm_schedule_runtime_from_cfg(const alarm_schedule_cfg *cfg,
					    alarm_schedule_t *out)
{
	int i;
	int p;

	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	if (!cfg)
		return;
	out->day_count = cfg->day_count;
	for (i = 0; i < cfg->day_count && i < NET_WEEKDAY_COUNT; ++i) {
		int n = 0;

		out->days[i].weekday = cfg->days[i].weekday;
		for (p = 0; p < cfg->days[i].period_count &&
			    p < NET_ALARM_SCHEDULE_MAX_PERIODS;
		     ++p) {
			int start_sec;
			int end_sec;

			if (time_parse_hms(cfg->days[i].periods[p].start_time, 0,
					   &start_sec) != 0 ||
			    time_parse_hms(cfg->days[i].periods[p].end_time, 1,
					   &end_sec) != 0) {
				LOGW("alarm schedule drop period weekday=%d '%s'-'%s'",
				     (int)cfg->days[i].weekday,
				     cfg->days[i].periods[p].start_time,
				     cfg->days[i].periods[p].end_time);
				continue;
			}
			out->days[i].periods[n].start_sec = start_sec;
			out->days[i].periods[n].end_sec = end_sec;
			n++;
		}
		out->days[i].period_count = n;
	}
}

static void set_str(char *dst, size_t size, const char *src);

static void hsi_runtime_from_cfg(const hsi_info_cfg *cfg,
				 const recipe_info_cfg *recipe, hsi_info_t *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	if (!cfg)
		return;
	set_str(out->name, sizeof(out->name), cfg->name);
	set_str(out->model, sizeof(out->model), cfg->model);
	set_str(out->spec, sizeof(out->spec), cfg->spec);
	set_str(out->serial_no, sizeof(out->serial_no), cfg->serial_no);
	set_str(out->id, sizeof(out->id), cfg->id);
	set_str(out->firmware_name, sizeof(out->firmware_name),
		cfg->firmware_name);
	set_str(out->firmware_version, sizeof(out->firmware_version),
		cfg->firmware_version);
	set_str(out->manufacture_date, sizeof(out->manufacture_date),
		cfg->manufacture_date);
	if (!recipe)
		return;
	set_str(out->brand, sizeof(out->brand), recipe->brand);
	set_str(out->company, sizeof(out->company), recipe->company);
}

static void time_runtime_from_cfg(const time_info_cfg *cfg, time_info_t *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	if (!cfg)
		return;
	out->time_mode = cfg->time_mode;
	set_str(out->local_time, sizeof(out->local_time), cfg->local_time);
	set_str(out->time_zone, sizeof(out->time_zone), cfg->time_zone);
}

static void ntp_runtime_from_cfg(const ntp_info_cfg *cfg, ntp_info_t *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	if (!cfg)
		return;
	set_str(out->host_name, sizeof(out->host_name), cfg->host_name);
	out->port_no = cfg->port_no;
	out->syn_interval = cfg->syn_interval;
}

static void port_runtime_from_cfg(const port_info_cfg *cfg, port_info_t *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	if (!cfg)
		return;
	out->http_port_no = cfg->http_port_no;
	out->rtsp_port_no = cfg->rtsp_port_no;
	out->rtp_port_no = cfg->rtp_port_no;
}

static void network_runtime_from_cfg(const network_info_cfg *cfg,
				     network_info_t *out)
{
	int i;

	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	if (!cfg)
		return;
	out->id = cfg->id;
	set_str(out->name, sizeof(out->name), cfg->name);
	set_str(out->ip, sizeof(out->ip), cfg->ip);
	set_str(out->netmask, sizeof(out->netmask), cfg->netmask);
	out->dhcp = cfg->dhcp;
	out->gateway_count = cfg->gateway_count;
	if (out->gateway_count > NET_MAX_ARRAY)
		out->gateway_count = NET_MAX_ARRAY;
	for (i = 0; i < out->gateway_count; ++i)
		set_str(out->gateway[i], sizeof(out->gateway[i]),
			cfg->gateway[i]);
	out->dns_count = cfg->dns_count;
	if (out->dns_count > NET_MAX_ARRAY)
		out->dns_count = NET_MAX_ARRAY;
	for (i = 0; i < out->dns_count; ++i)
		set_str(out->dns[i], sizeof(out->dns[i]), cfg->dns[i]);
}

static int clamp_pixel_u16(int value)
{
	if (value < 0)
		return 0;
	if (value > 65535)
		return 65535;
	return value;
}

static void alarm_regions_runtime_from_cfg(const alarm_region_cfg *cfg, int count,
					   alarm_region_t *out, int *out_count)
{
	int n = count;
	int i;
	int p;

	if (!out || !out_count)
		return;
	if (n < 0)
		n = 0;
	if (n > NET_MAX_ALARM_REGIONS)
		n = NET_MAX_ALARM_REGIONS;
	memset(out, 0, sizeof(alarm_region_t) * NET_MAX_ALARM_REGIONS);
	*out_count = n;
	if (!cfg)
		return;
	for (i = 0; i < n; ++i) {
		int pc = cfg[i].point_count;

		if (pc < 0)
			pc = 0;
		if (pc > NET_MAX_MARKER_POINTS)
			pc = NET_MAX_MARKER_POINTS;
		out[i].id = cfg[i].id < 0 ? 0u : (uint32_t)cfg[i].id;
		out[i].point_count = pc;
		for (p = 0; p < pc; ++p) {
			out[i].points[p].x =
				(uint16_t)clamp_pixel_u16(cfg[i].points[p].x);
			out[i].points[p].y =
				(uint16_t)clamp_pixel_u16(cfg[i].points[p].y);
		}
	}
}

static void intrusion_runtime_from_cfg(const intrusion_alarm_cfg *cfg,
				       intrusion_alarm_t *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	if (!cfg)
		return;
	out->enabled = cfg->enabled;
	out->no_repeat_minutes = cfg->no_repeat_minutes;
	out->sensitivity = cfg->sensitivity;
	out->record_duration_sec = cfg->record_duration_sec;
	alarm_regions_runtime_from_cfg(cfg->region, cfg->region_count,
				       out->region, &out->region_count);
}

static void high_temp_runtime_from_cfg(const high_temp_alarm_cfg *cfg,
				       high_temp_alarm_t *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	if (!cfg)
		return;
	out->enabled = cfg->enabled;
	out->no_repeat_minutes = cfg->no_repeat_minutes;
	out->alarm_temp = cfg->alarm_temp;
	out->record_duration_sec = cfg->record_duration_sec;
	alarm_regions_runtime_from_cfg(cfg->region, cfg->region_count,
				       out->region, &out->region_count);
}

static void temp_detect_runtime_from_cfg(const temp_detect_alarm_cfg *cfg,
					 temp_detect_alarm_t *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	if (!cfg)
		return;
	out->enabled = cfg->enabled;
	out->sensitivity = cfg->sensitivity;
	alarm_regions_runtime_from_cfg(cfg->region, cfg->region_count,
				       out->region, &out->region_count);
}

static void alarm_trigger_runtime_from_cfg(const alarm_trigger_cfg *cfg,
					   alarm_trigger_t *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	if (!cfg)
		return;
	out->trigger_ftp_enabled = cfg->trigger_ftp_enabled;
	out->trigger_webhook_enabled = cfg->trigger_webhook_enabled;
	out->trigger_record_enabled = cfg->trigger_record_enabled;
}

static void ftp_runtime_from_cfg(const ftp_info_cfg *cfg, ftp_info_t *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	if (!cfg)
		return;
	out->use_ssl = cfg->use_ssl;
	set_str(out->ip, sizeof(out->ip), cfg->ip);
	out->port_no = cfg->port_no;
	set_str(out->user_name, sizeof(out->user_name), cfg->user_name);
	set_str(out->pwd, sizeof(out->pwd), cfg->pwd);
	out->enable_annoy = cfg->enable_annoy;
	set_str(out->path_template, sizeof(out->path_template),
		cfg->path_template);
}

static void webhook_runtime_from_cfg(const webhook_info_cfg *cfg,
				     webhook_info_t *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	if (!cfg)
		return;
	set_str(out->url, sizeof(out->url), cfg->url);
	out->id = cfg->id;
}

static void thermal_runtime_from_cfg(const thermal_settings_cfg *cfg,
				     thermal_settings_t *out)
{
	int n;

	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	if (!cfg)
		return;
	out->shutter_mode = cfg->shutter_mode;
	out->shutter_interval_min = cfg->shutter_interval_min;
	out->range_id = cfg->range_id;
	out->emissivity = cfg->emissivity;
	out->distance = cfg->distance;
	out->refl_temp = cfg->refl_temp;
	out->atm_temp = cfg->atm_temp;
	out->rel_humidity = cfg->rel_humidity;
	out->temp_unit = cfg->temp_unit;
	out->distance_unit = cfg->distance_unit;
	out->color_dist = cfg->color_dist;
	out->palette_ref_no = cfg->palette_ref_no;
	out->palette_inverted = cfg->palette_inverted;
	n = cfg->palette_color_count;
	if (n > NET_MAX_PALETTE_COLORS)
		n = NET_MAX_PALETTE_COLORS;
	out->palette_color_count = n;
	if (n > 0)
		memcpy(out->palette_colors, cfg->palette_colors,
		       sizeof(out->palette_colors[0]) * (size_t)n);
	out->gain_mode = cfg->gain_mode;
	out->gain_max = cfg->gain_max;
	out->gain_min = cfg->gain_min;
	out->gain_fixed_span = cfg->gain_fixed_span;
	out->gain_span = cfg->gain_span;
}

static void image_runtime_from_cfg(const image_settings_cfg *cfg,
				   image_settings_t *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	if (!cfg)
		return;
	out->flip_mode = cfg->flip_mode;
	out->rotation = cfg->rotation;
	out->contrast = cfg->contrast;
	out->brightness = cfg->brightness;
	out->dde_enable = cfg->dde_enable;
	out->dde_value = cfg->dde_value;
}

static void storage_runtime_from_cfg(const storage_volume_cfg *cfg,
				     storage_volume_t *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	if (!cfg)
		return;
	out->id = cfg->id;
	set_str(out->name, sizeof(out->name), cfg->name);
	out->attr = cfg->attr;
	out->recycling = cfg->recycling;
}

static const cfg_field_t stor_seal_fields[] = {
	CFG_BOOL(seal_param_cfg, sealed, "sealed"),
};

static const cfg_field_t stor_port_fields[] = {
	CFG_INT(port_info_cfg, http_port_no, "http_port_no"),
	CFG_INT(port_info_cfg, rtsp_port_no, "rtsp_port_no"),
	CFG_INT(port_info_cfg, rtp_port_no, "rtp_port_no"),
};

static const cfg_field_t stor_time_fields[] = {
	CFG_INT(time_info_cfg, time_mode, "time_mode"),
	CFG_STRING(time_info_cfg, local_time, "local_time"),
	CFG_STRING(time_info_cfg, time_zone, "time_zone"),
};

static const cfg_field_t stor_ntp_fields[] = {
	CFG_STRING(ntp_info_cfg, host_name, "host_name"),
	CFG_INT(ntp_info_cfg, port_no, "port_no"),
	CFG_INT(ntp_info_cfg, syn_interval, "syn_interval"),
};

static const cfg_field_t stor_hsi_fields[] = {
	CFG_STRING(hsi_info_cfg, name, "name"),
	CFG_STRING(hsi_info_cfg, model, "model"),
	CFG_STRING(hsi_info_cfg, spec, "spec"),
	CFG_STRING(hsi_info_cfg, serial_no, "serial_no"),
	CFG_STRING(hsi_info_cfg, id, "id"),
	CFG_STRING(hsi_info_cfg, firmware_name, "firmware_name"),
	CFG_STRING(hsi_info_cfg, firmware_version, "firmware_version"),
	CFG_STRING(hsi_info_cfg, manufacture_date, "manufacture_date"),
};

static const cfg_field_t stor_recipe_info_fields[] = {
	CFG_STRING(recipe_info_cfg, company, "Product_Company"),
	CFG_STRING(recipe_info_cfg, brand, "Product_Brand"),
	CFG_STRING(recipe_info_cfg, language, "Language_DefaultLanguage"),
};

static const cfg_field_t stor_network_fields[] = {
	CFG_INT(network_info_cfg, id, "id"),
	CFG_STRING(network_info_cfg, name, "name"),
	CFG_STRING(network_info_cfg, ip, "ip"),
	CFG_STRING(network_info_cfg, netmask, "netmask"),
	CFG_BOOL(network_info_cfg, dhcp, "dhcp"),
	CFG_STR_ARRAY(network_info_cfg, gateway, gateway_count, "gateway",
		      NET_MAX_ARRAY),
	CFG_STR_ARRAY(network_info_cfg, dns, dns_count, "dns", NET_MAX_ARRAY),
};

static const cfg_field_t stor_alarm_region_point_fields[] = {
	CFG_INT(alarm_region_point_cfg, x, "x"),
	CFG_INT(alarm_region_point_cfg, y, "y"),
};

static const cfg_field_t stor_alarm_region_fields[] = {
	CFG_INT(alarm_region_cfg, id, "id"),
	CFG_OBJ_ARRAY(alarm_region_cfg, points, point_count, "points",
		      alarm_region_point_cfg, stor_alarm_region_point_fields,
		      CFG_FIELD_COUNT(stor_alarm_region_point_fields),
		      NET_MAX_MARKER_POINTS),
};

static const cfg_field_t stor_intrusion_alarm_fields[] = {
	CFG_BOOL(intrusion_alarm_cfg, enabled, "enabled"),
	CFG_INT(intrusion_alarm_cfg, no_repeat_minutes, "no_repeat_minutes"),
	CFG_INT(intrusion_alarm_cfg, sensitivity, "sensitivity"),
	CFG_INT(intrusion_alarm_cfg, record_duration_sec, "record_duration_sec"),
	CFG_OBJ_ARRAY(intrusion_alarm_cfg, region, region_count, "region",
		      alarm_region_cfg, stor_alarm_region_fields,
		      CFG_FIELD_COUNT(stor_alarm_region_fields),
		      NET_MAX_ALARM_REGIONS),
};

static const cfg_field_t stor_high_temp_alarm_fields[] = {
	CFG_BOOL(high_temp_alarm_cfg, enabled, "enabled"),
	CFG_INT(high_temp_alarm_cfg, no_repeat_minutes, "no_repeat_minutes"),
	CFG_FLOAT(high_temp_alarm_cfg, alarm_temp, "alarm_temp"),
	CFG_INT(high_temp_alarm_cfg, record_duration_sec, "record_duration_sec"),
	CFG_OBJ_ARRAY(high_temp_alarm_cfg, region, region_count, "region",
		      alarm_region_cfg, stor_alarm_region_fields,
		      CFG_FIELD_COUNT(stor_alarm_region_fields),
		      NET_MAX_ALARM_REGIONS),
};

static const cfg_field_t stor_temp_detect_alarm_fields[] = {
	CFG_BOOL(temp_detect_alarm_cfg, enabled, "enabled"),
	CFG_INT(temp_detect_alarm_cfg, sensitivity, "sensitivity"),
	CFG_OBJ_ARRAY(temp_detect_alarm_cfg, region, region_count, "region",
		      alarm_region_cfg, stor_alarm_region_fields,
		      CFG_FIELD_COUNT(stor_alarm_region_fields),
		      NET_MAX_ALARM_REGIONS),
};

static const cfg_field_t stor_alarm_trigger_fields[] = {
	CFG_BOOL(alarm_trigger_cfg, trigger_ftp_enabled, "trigger_ftp_enabled"),
	CFG_BOOL(alarm_trigger_cfg, trigger_webhook_enabled,
		 "trigger_webhook_enabled"),
	CFG_BOOL(alarm_trigger_cfg, trigger_record_enabled,
		 "trigger_record_enabled"),
};

static const cfg_field_t stor_alarm_period_fields[] = {
	CFG_STRING(alarm_period_cfg, start_time, "start_time"),
	CFG_STRING(alarm_period_cfg, end_time, "end_time"),
};

static const cfg_field_t stor_alarm_day_fields[] = {
	CFG_INT(alarm_day_cfg, weekday, "weekday"),
	CFG_OBJ_ARRAY(alarm_day_cfg, periods, period_count, "periods",
		      alarm_period_cfg, stor_alarm_period_fields,
		      CFG_FIELD_COUNT(stor_alarm_period_fields),
		      NET_ALARM_SCHEDULE_MAX_PERIODS),
};

static const cfg_field_t stor_alarm_schedule_fields[] = {
	CFG_OBJ_ARRAY(alarm_schedule_cfg, days, day_count, "days", alarm_day_cfg,
		      stor_alarm_day_fields,
		      CFG_FIELD_COUNT(stor_alarm_day_fields), NET_WEEKDAY_COUNT),
};

static const cfg_field_t stor_ftp_info_fields[] = {
	CFG_BOOL(ftp_info_cfg, use_ssl, "use_ssl"),
	CFG_STRING(ftp_info_cfg, ip, "ip"),
	CFG_INT(ftp_info_cfg, port_no, "port_no"),
	CFG_STRING(ftp_info_cfg, user_name, "user_name"),
	CFG_STRING(ftp_info_cfg, pwd, "pwd"),
	CFG_BOOL(ftp_info_cfg, enable_annoy, "enable_annoy"),
	CFG_STRING(ftp_info_cfg, path_template, "path_template"),
};

static const cfg_field_t stor_webhook_fields[] = {
	CFG_STRING(webhook_info_cfg, url, "url"),
	CFG_INT(webhook_info_cfg, id, "id"),
};

static const cfg_field_t stor_thermal_fields[] = {
	CFG_INT(thermal_settings_cfg, shutter_mode, "shutter_mode"),
	CFG_INT(thermal_settings_cfg, shutter_interval_min,
		"shutter_interval_min"),
	CFG_INT(thermal_settings_cfg, range_id, "range_id"),
	CFG_FLOAT(thermal_settings_cfg, emissivity, "emissivity"),
	CFG_FLOAT(thermal_settings_cfg, distance, "distance"),
	CFG_FLOAT(thermal_settings_cfg, refl_temp, "refl_temp"),
	CFG_FLOAT(thermal_settings_cfg, atm_temp, "atm_temp"),
	CFG_FLOAT(thermal_settings_cfg, rel_humidity, "rel_humidity"),
	CFG_INT(thermal_settings_cfg, temp_unit, "temp_unit"),
	CFG_INT(thermal_settings_cfg, distance_unit, "distance_unit"),
	CFG_INT(thermal_settings_cfg, color_dist, "color_dist"),
	CFG_INT(thermal_settings_cfg, palette_ref_no, "palette_ref_no"),
	CFG_BOOL(thermal_settings_cfg, palette_inverted, "palette_inverted"),
	CFG_INT_ARRAY(thermal_settings_cfg, palette_colors, palette_color_count,
		      "palette_colors", NET_MAX_PALETTE_COLORS),
	CFG_INT(thermal_settings_cfg, gain_mode, "gain_mode"),
	CFG_FLOAT(thermal_settings_cfg, gain_max, "gain_max"),
	CFG_FLOAT(thermal_settings_cfg, gain_min, "gain_min"),
	CFG_BOOL(thermal_settings_cfg, gain_fixed_span, "gain_fixed_span"),
	CFG_FLOAT(thermal_settings_cfg, gain_span, "gain_span"),
};

static const cfg_field_t stor_image_fields[] = {
	CFG_INT(image_settings_cfg, flip_mode, "flip_mode"),
	CFG_INT(image_settings_cfg, rotation, "rotation"),
	CFG_INT(image_settings_cfg, contrast, "contrast"),
	CFG_INT(image_settings_cfg, brightness, "brightness"),
	CFG_BOOL(image_settings_cfg, dde_enable, "dde_enable"),
	CFG_INT(image_settings_cfg, dde_value, "dde_value"),
};

static const cfg_field_t stor_storage_fields[] = {
	CFG_INT(storage_volume_cfg, id, "id"),
	CFG_STRING(storage_volume_cfg, name, "name"),
	CFG_INT(storage_volume_cfg, attr, "attr"),
	CFG_BOOL(storage_volume_cfg, recycling, "recycling"),
};

static const cfg_field_t stor_legacy_record_fields[] = {
	CFG_INT(legacy_record_config_cfg, record_duration_sec,
		"record_duration_sec"),
};

static const cfg_field_t stor_log_config_fields[] = {
	CFG_BOOL(log_cfg, enabled, "enabled"),
	CFG_INT(log_cfg, level, "level"),
	CFG_INT(log_cfg, max_file_size, "max_file_size"),
	CFG_STRING(log_cfg, file_path, "file_path"),
};

static void load_alarms(void);
static void load_webhook_cfg(void);
static void config_set_defaults(void);
static void config_sync_runtime(void);
static void config_apply_system_time(int ntp_mode, const char *time_zone,
				     const char *local_time, int restore_saved);
int config_set_hsi_info(const hsi_info_cfg *info);

static const char *const factory_reset_cfg_paths[] = {
	NET_CFG_TIME_PATH,
	NET_CFG_NTP_PATH,
	NET_CFG_NETWORK_PATH,
	NET_CFG_PORT_PATH,
	NET_CFG_LOG_PATH,
	NET_CFG_ALARM_INTRUSION_PATH,
	NET_CFG_ALARM_HIGH_TEMP_PATH,
	NET_CFG_ALARM_TEMP_DETECT_PATH,
	NET_CFG_ALARM_TRIGGER_PATH,
	NET_CFG_ALARM_TRIGGER_INTRUSION_PATH,
	NET_CFG_ALARM_TRIGGER_HIGH_TEMP_PATH,
	NET_CFG_ALARM_TRIGGER_TEMP_DETECT_PATH,
	NET_CFG_ALARM_SCHEDULE_INTRUSION_PATH,
	NET_CFG_ALARM_SCHEDULE_HIGH_TEMP_PATH,
	NET_CFG_ALARM_SCHEDULE_TEMP_DETECT_PATH,
	/* Pre-rename filenames; keep deleting them on factory reset. */
	"/etc/cfg/alarm/body_temp.json",
	"/etc/cfg/alarm/trigger_body_temp.json",
	"/etc/cfg/alarm/schedule_body_temp.json",
	NET_CFG_RECORD_CONFIG_PATH,
	NET_CFG_FTP_PATH,
	NET_CFG_WEBHOOK_PATH,
	NET_CFG_THERMAL_PATH,
	NET_CFG_IMAGE_PATH,
	NET_CFG_STORAGE_PATH,
	SQLITE_DB_PATH,
	SQLITE_DB_PATH "-journal",
	NULL,
};

static void migrate_renamed_cfg(const char *old_path, const char *new_path)
{
	if (!old_path || !new_path || file_exists(new_path) ||
	    !file_exists(old_path))
		return;
	if (rename(old_path, new_path) != 0)
		LOGW("config: rename %s -> %s failed: %s", old_path, new_path,
		     strerror(errno));
}

static void set_str(char *dst, size_t size, const char *src)
{
	if (!dst || size == 0)
		return;
	snprintf(dst, size, "%s", src ? src : "");
}

static int config_save_and_sync(const char *path, const void *data,
				const cfg_field_t *fields, int count)
{
	if (cfg_save_file(path, data, fields, count) != 0)
		return -1;
	config_sync_runtime();
	return 0;
}

static int save_array_cfg(const char *path, const void *array, int count,
			  size_t item_size, const cfg_field_t *fields, int fc)
{
	json_t arr = cfg_array_to_json(array, count, item_size, fields, fc);

	if (!arr)
		return -1;
	int ret = json_save_file(path, arr);
	json_free(arr);
	return ret;
}

static int load_array_cfg(const char *path, void *array, int max_count,
			  size_t item_size, const cfg_field_t *fields, int fc,
			  int *out_count)
{
	json_t json = NULL;
	int ret;

	if (json_load_file(path, &json) != 0) {
		LOGW("Config not found or invalid: %s", path);
		return -1;
	}
	ret = cfg_array_from_json(json, array, max_count, item_size, fields,
				  fc, out_count);
	json_free(json);
	return ret;
}

static void config_set_defaults(void)
{
	int i;

	memset(&config_app, 0, sizeof(config_app));
	config_app.recipe_info = (recipe_info_cfg)DEFAULT_RECIPE_INFO;
	config_app.time_info = (time_info_cfg)DEFAULT_TIME_INFO;
	config_app.ntp_server = (ntp_info_cfg)DEFAULT_NTP_INFO;
	config_app.port_info = (port_info_cfg)DEFAULT_PORT_INFO;
	config_app.seal_param = (seal_param_cfg)DEFAULT_SEAL_PARAM;
	config_app.intrusion_alarm = (intrusion_alarm_cfg)DEFAULT_INTRUSION_ALARM;
	config_app.high_temp_alarm = (high_temp_alarm_cfg)DEFAULT_HIGH_TEMP_ALARM;
	config_app.temp_detect_alarm = (temp_detect_alarm_cfg)DEFAULT_TEMP_DETECT_ALARM;
	for (i = 0; i < NET_PARKIA_ALARM_TYPE_COUNT; ++i)
		config_app.alarm_triggers[i] =
			(alarm_trigger_cfg)DEFAULT_ALARM_TRIGGER;
	for (i = 0; i < NET_PARKIA_ALARM_TYPE_COUNT; ++i)
		alarm_schedule_cfg_set_default(&config_app.alarm_schedules[i]);
	config_app.ftp_info = (ftp_info_cfg)DEFAULT_FTP_INFO;
	config_app.thermal = (thermal_settings_cfg)DEFAULT_THERMAL_SETTINGS;
	config_app.image = (image_settings_cfg)DEFAULT_IMAGE_SETTINGS;
	config_app.storage = (storage_volume_cfg)DEFAULT_STORAGE_VOLUME;
	config_app.log_config = (log_cfg)DEFAULT_LOG_CONFIG;
	config_app.networks[0] = (network_info_cfg)DEFAULT_NETWORK_ITEM;
	config_app.network_count = 1;
}

static void config_apply_system_time(int ntp_mode, const char *time_zone,
				     const char *local_time, int restore_saved)
{
	time_t utc;

	time_tz_apply(time_zone);
	if (restore_saved && rtc_sync_system_time() == 0)
		return;
	if (ntp_mode)
		return;
	if (time_set_datetime(local_time, &utc) == 0)
		rtc_write(utc);
}

static void config_sync_runtime(void)
{
	int i;
	int n;

	pthread_mutex_lock(&config_lock);
	hsi_runtime_from_cfg(&config_app.hsi_info, &config_app.recipe_info,
			     &g_config.hsi_info);
	time_runtime_from_cfg(&config_app.time_info, &g_config.time_info);
	ntp_runtime_from_cfg(&config_app.ntp_server, &g_config.ntp_server);
	port_runtime_from_cfg(&config_app.port_info, &g_config.port_info);
	n = config_app.network_count;
	if (n < 0)
		n = 0;
	if (n > NET_MAX_NETWORKS)
		n = NET_MAX_NETWORKS;
	g_config.network_count = n;
	memset(g_config.networks, 0, sizeof(g_config.networks));
	for (i = 0; i < n; ++i)
		network_runtime_from_cfg(&config_app.networks[i],
					 &g_config.networks[i]);
	intrusion_runtime_from_cfg(&config_app.intrusion_alarm,
				   &g_config.intrusion_alarm);
	high_temp_runtime_from_cfg(&config_app.high_temp_alarm,
				   &g_config.high_temp_alarm);
	temp_detect_runtime_from_cfg(&config_app.temp_detect_alarm,
				     &g_config.temp_detect_alarm);
	for (i = 0; i < NET_PARKIA_ALARM_TYPE_COUNT; ++i) {
		alarm_trigger_runtime_from_cfg(&config_app.alarm_triggers[i],
					       &g_config.alarm_triggers[i]);
		alarm_schedule_runtime_from_cfg(&config_app.alarm_schedules[i],
						&g_config.alarm_schedules[i]);
	}
	ftp_runtime_from_cfg(&config_app.ftp_info, &g_config.ftp_info);
	n = config_app.webhook_count;
	if (n < 0)
		n = 0;
	if (n > NET_MAX_WEBHOOKS)
		n = NET_MAX_WEBHOOKS;
	g_config.webhook_count = n;
	memset(g_config.webhooks, 0, sizeof(g_config.webhooks));
	for (i = 0; i < n; ++i)
		webhook_runtime_from_cfg(&config_app.webhooks[i],
					 &g_config.webhooks[i]);
	thermal_runtime_from_cfg(&config_app.thermal, &g_config.thermal);
	image_runtime_from_cfg(&config_app.image, &g_config.image);
	storage_runtime_from_cfg(&config_app.storage, &g_config.storage);
	pthread_mutex_unlock(&config_lock);
}

static void load_hsi(void)
{
	cfg_load_file(NET_CFG_HSI_PATH, &config_app.hsi_info, stor_hsi_fields,
		      CFG_FIELD_COUNT(stor_hsi_fields));
}

static void load_recipe(void)
{
	cfg_load_file(NET_CFG_RECIPE_PATH, &config_app.recipe_info,
		      stor_recipe_info_fields,
		      CFG_FIELD_COUNT(stor_recipe_info_fields));
}

static void load_time(void)
{
	cfg_load_file(NET_CFG_TIME_PATH, &config_app.time_info, stor_time_fields,
		      CFG_FIELD_COUNT(stor_time_fields));
	cfg_load_file(NET_CFG_NTP_PATH, &config_app.ntp_server, stor_ntp_fields,
		      CFG_FIELD_COUNT(stor_ntp_fields));
}

static void load_network(void)
{
	int i;

	load_array_cfg(NET_CFG_NETWORK_PATH, config_app.networks,
		       NET_MAX_NETWORKS, sizeof(network_info_cfg),
		       stor_network_fields,
		       CFG_FIELD_COUNT(stor_network_fields),
		       &config_app.network_count);
	if (config_app.network_count <= 0) {
		config_app.networks[0] = (network_info_cfg)DEFAULT_NETWORK_ITEM;
		config_app.network_count = 1;
		return;
	}
	for (i = 0; i < config_app.network_count; i++) {
		if (!config_app.networks[i].name[0])
			snprintf(config_app.networks[i].name,
				 sizeof(config_app.networks[i].name), "%s",
				 NETWORK_IFACE_WLAN);
	}
}

static void load_port(void)
{
	cfg_load_file(NET_CFG_PORT_PATH, &config_app.port_info, stor_port_fields,
		      CFG_FIELD_COUNT(stor_port_fields));
}

static void load_seal(void)
{
	cfg_load_file(NET_CFG_SEAL_PATH, &config_app.seal_param, stor_seal_fields,
		      CFG_FIELD_COUNT(stor_seal_fields));
}

static void load_log(void)
{
	cfg_load_file(NET_CFG_LOG_PATH, &config_app.log_config, stor_log_config_fields,
		      CFG_FIELD_COUNT(stor_log_config_fields));
}

static void load_thermal(void)
{
	cfg_load_file(NET_CFG_THERMAL_PATH, &config_app.thermal,
		      stor_thermal_fields, CFG_FIELD_COUNT(stor_thermal_fields));
}

static void load_image(void)
{
	cfg_load_file(NET_CFG_IMAGE_PATH, &config_app.image,
		      stor_image_fields, CFG_FIELD_COUNT(stor_image_fields));
}

/* Old JSON: 0=rw, 1=redundant, 2=readonly. New: 0=rw, 1=readonly. */
static int storage_attr_normalize(int attr)
{
	if (attr == NET_STORAGE_ATTR_READONLY || attr == 2)
		return NET_STORAGE_ATTR_READONLY;
	return NET_STORAGE_ATTR_RW;
}

static void load_storage(void)
{
	int attr;

	cfg_load_file(NET_CFG_STORAGE_PATH, &config_app.storage,
		      stor_storage_fields, CFG_FIELD_COUNT(stor_storage_fields));
	config_app.storage.id = NET_STORAGE_VOLUME_ID;
	if (!config_app.storage.name[0])
		snprintf(config_app.storage.name,
			 sizeof(config_app.storage.name), "sd0");
	attr = storage_attr_normalize(config_app.storage.attr);
	if (attr != config_app.storage.attr) {
		config_app.storage.attr = attr;
		cfg_save_file(NET_CFG_STORAGE_PATH, &config_app.storage,
			      stor_storage_fields,
			      CFG_FIELD_COUNT(stor_storage_fields));
	}
	config_app.storage.recycling = config_app.storage.recycling ? 1 : 0;
}

static void apply_log_config(void)
{
	log_apply_config(config_app.log_config.enabled, config_app.log_config.level,
			 config_app.log_config.max_file_size,
			 config_app.log_config.file_path);
}

static void apply_storage(void)
{
	if (sd_card_init(g_config.storage.attr ==
			 NET_STORAGE_ATTR_READONLY) != 0)
		LOGW("sd_card_init failed");
}

static int network_info_same(const network_info_cfg *a,
			     const network_info_cfg *b)
{
	int i;

	if (!a || !b)
		return 0;
	if (a->id != b->id || a->dhcp != b->dhcp)
		return 0;
	if (strcmp(a->name, b->name) != 0 || strcmp(a->ip, b->ip) != 0 ||
	    strcmp(a->netmask, b->netmask) != 0)
		return 0;
	if (a->gateway_count != b->gateway_count || a->dns_count != b->dns_count)
		return 0;
	for (i = 0; i < a->gateway_count && i < NET_MAX_ARRAY; i++) {
		if (strcmp(a->gateway[i], b->gateway[i]) != 0)
			return 0;
	}
	for (i = 0; i < a->dns_count && i < NET_MAX_ARRAY; i++) {
		if (strcmp(a->dns[i], b->dns[i]) != 0)
			return 0;
	}
	return 1;
}

static int network_array_same(const network_info_cfg *a, int a_count,
			      const network_info_cfg *b, int b_count)
{
	int i;

	if (a_count != b_count)
		return 0;
	for (i = 0; i < a_count; i++) {
		if (!network_info_same(&a[i], &b[i]))
			return 0;
	}
	return 1;
}

static void normalize_network_ifname(network_info_cfg *info)
{
	if (!info)
		return;
	if (!info->name[0])
		snprintf(info->name, sizeof(info->name), "%s",
			 NETWORK_IFACE_WLAN);
}

int config_init(void)
{
	net_common_set_runtime_defaults();
	config_set_defaults();
	file_ensure_dir(NET_CFG_TIME_PATH);
	file_ensure_dir(NET_CFG_NTP_PATH);
	file_ensure_dir(NET_CFG_NETWORK_PATH);
	file_ensure_dir(NET_CFG_HSI_PATH);
	file_ensure_dir(NET_CFG_SEAL_PATH);
	file_ensure_dir(NET_CFG_RECIPE_PATH);
	file_ensure_dir(NET_CFG_PORT_PATH);
	file_ensure_dir(NET_CFG_LOG_PATH);
	file_ensure_dir(NET_CFG_ALARM_INTRUSION_PATH);
	file_ensure_dir(NET_CFG_ALARM_SCHEDULE_INTRUSION_PATH);
	file_ensure_dir(NET_CFG_ALARM_SCHEDULE_HIGH_TEMP_PATH);
	file_ensure_dir(NET_CFG_ALARM_SCHEDULE_TEMP_DETECT_PATH);
	file_ensure_dir(NET_CFG_FTP_PATH);
	file_ensure_dir(NET_CFG_WEBHOOK_PATH);
	file_ensure_dir(NET_CFG_THERMAL_PATH);
	file_ensure_dir(NET_CFG_IMAGE_PATH);
	file_ensure_dir(NET_CFG_STORAGE_PATH);
	file_mkdir_p(NET_TMP_DIR);
	file_mkdir_p(NET_UPGRADE_DIR);
	load_hsi();
	load_recipe();
	load_time();
	load_network();
	load_port();
	load_alarms();
	load_seal();
	load_log();
	load_thermal();
	load_image();
	load_storage();
	apply_log_config();
	config_apply_system_time(
		config_app.time_info.time_mode == NET_TIME_MODE_NTP,
		config_app.time_info.time_zone,
		config_app.time_info.local_time, 1);
	config_sync_runtime();
	apply_storage();
	LOGI("config_init done");
	return 0;
}

void config_uninit(void)
{
}

hsi_info_cfg *config_get_hsi_info(void)
{
	return &config_app.hsi_info;
}

recipe_info_cfg *config_get_recipe_info(void)
{
	return &config_app.recipe_info;
}


int config_set_hsi_info(const hsi_info_cfg *info)
{
	if (!info)
		return -1;
	config_app.hsi_info = *info;
	if (config_save_and_sync(NET_CFG_HSI_PATH, &config_app.hsi_info,
				 stor_hsi_fields,
				 CFG_FIELD_COUNT(stor_hsi_fields)) != 0)
		return -1;
	return 0;
}

time_info_cfg *config_get_time_info(void)
{
	time_format_now(TIME_FMT_DATETIME, config_app.time_info.local_time,
			sizeof(config_app.time_info.local_time));
	return &config_app.time_info;
}

int config_set_time_info(const time_info_cfg *info)
{
	net_enum_time_mode_t prev_mode;
	time_info_cfg next;

	if (!info)
		return -1;

	prev_mode = (net_enum_time_mode_t)config_app.time_info.time_mode;
	next = *info;
	if (next.time_mode == NET_TIME_MODE_LOCAL && next.local_time[0] == '\0')
		time_format_now(TIME_FMT_DATETIME, next.local_time,
				sizeof(next.local_time));

	config_app.time_info = next;
	config_apply_system_time(next.time_mode == NET_TIME_MODE_NTP,
				 next.time_zone, next.local_time, 0);

	if (config_save_and_sync(NET_CFG_TIME_PATH, &config_app.time_info,
				 stor_time_fields,
				 CFG_FIELD_COUNT(stor_time_fields)) != 0)
		return -1;

	if (prev_mode != NET_TIME_MODE_NTP &&
	    next.time_mode == NET_TIME_MODE_NTP)
		main_process_request_task(NET_TASK_NTP_SYNC);
	return 0;
}

ntp_info_cfg *config_get_ntp_server(void)
{
	return &config_app.ntp_server;
}

int config_set_ntp_server(const ntp_info_cfg *info)
{
	if (!info)
		return -1;
	config_app.ntp_server = *info;
	if (config_save_and_sync(NET_CFG_NTP_PATH, &config_app.ntp_server,
				 stor_ntp_fields,
				 CFG_FIELD_COUNT(stor_ntp_fields)) != 0)
		return -1;
	if (g_config.time_info.time_mode == NET_TIME_MODE_NTP)
		main_process_request_task(NET_TASK_NTP_SYNC);
	return 0;
}

int config_get_networks(network_info_cfg *networks, int *count)
{
	int i;

	if (!networks || !count)
		return -1;
	for (i = 0; i < config_app.network_count; ++i)
		networks[i] = config_app.networks[i];
	*count = config_app.network_count;
	return 0;
}

network_info_cfg *config_get_network(int id)
{
	int i;

	for (i = 0; i < config_app.network_count; ++i) {
		if (config_app.networks[i].id == id)
			return &config_app.networks[i];
	}
	return NULL;
}

int config_set_network(int id, const network_info_cfg *network)
{
	network_info_cfg target;
	int i;

	if (!network)
		return -1;

	target = *network;
	target.id = id;
	normalize_network_ifname(&target);
	LOGI("config_set_network: id=%d name=%s dhcp=%d ip=%s netmask=%s",
	     target.id, target.name, target.dhcp, target.ip, target.netmask);

	for (i = 0; i < config_app.network_count; i++) {
		if (config_app.networks[i].id == id) {
			network_info_cfg old = config_app.networks[i];

			if (network_info_same(&old, &target)) {
				LOGI("config_set_network: unchanged id=%d, skip save",
				     target.id);
				config_sync_runtime();
				return 0;
			}
			config_app.networks[i] = target;
			if (save_array_cfg(
				NET_CFG_NETWORK_PATH, config_app.networks,
				config_app.network_count,
				sizeof(network_info_cfg), stor_network_fields,
				CFG_FIELD_COUNT(stor_network_fields)) != 0) {
				config_app.networks[i] = old;
				return -1;
			}
			config_sync_runtime();
			return 0;
		}
	}

	if (config_app.network_count >= NET_MAX_NETWORKS)
		return -1;

	config_app.networks[config_app.network_count] = target;
	config_app.network_count++;
	if (save_array_cfg(NET_CFG_NETWORK_PATH, config_app.networks,
			   config_app.network_count, sizeof(network_info_cfg),
			   stor_network_fields,
			   CFG_FIELD_COUNT(stor_network_fields)) != 0) {
		config_app.network_count--;
		return -1;
	}
	config_sync_runtime();
	return 0;
}

int config_set_networks_batch(const network_info_cfg *networks, int count)
{
	network_info_cfg next[NET_MAX_NETWORKS];
	int i;

	if (!networks || count <= 0 || count > NET_MAX_NETWORKS)
		return -1;

	memcpy(next, networks, (size_t)count * sizeof(network_info_cfg));
	for (i = 0; i < count; i++)
		normalize_network_ifname(&next[i]);

	if (network_array_same(config_app.networks, config_app.network_count,
			       next, count)) {
		LOGI("config_set_networks_batch: unchanged count=%d, skip save",
		     count);
		config_sync_runtime();
		return 0;
	}

	memcpy(config_app.networks, next,
	       (size_t)count * sizeof(network_info_cfg));
	config_app.network_count = count;
	if (save_array_cfg(NET_CFG_NETWORK_PATH, config_app.networks,
			   config_app.network_count, sizeof(network_info_cfg),
			   stor_network_fields,
			   CFG_FIELD_COUNT(stor_network_fields)) != 0)
		return -1;
	config_sync_runtime();
	return 0;
}

int config_reset_factory_defaults(void)
{
	size_t i;
	int type_index;

	for (i = 0; factory_reset_cfg_paths[i] != NULL; i++) {
		if (remove(factory_reset_cfg_paths[i]) != 0 && errno != ENOENT)
			LOGW("factory reset: failed to remove %s",
			     factory_reset_cfg_paths[i]);
		else
			LOGI("factory reset: removed %s",
			     factory_reset_cfg_paths[i]);
	}

	config_app.time_info = (time_info_cfg)DEFAULT_TIME_INFO;
	config_app.ntp_server = (ntp_info_cfg)DEFAULT_NTP_INFO;
	config_app.port_info = (port_info_cfg)DEFAULT_PORT_INFO;
	config_app.intrusion_alarm = (intrusion_alarm_cfg)DEFAULT_INTRUSION_ALARM;
	config_app.high_temp_alarm = (high_temp_alarm_cfg)DEFAULT_HIGH_TEMP_ALARM;
	config_app.temp_detect_alarm = (temp_detect_alarm_cfg)DEFAULT_TEMP_DETECT_ALARM;
	for (type_index = 0; type_index < NET_PARKIA_ALARM_TYPE_COUNT;
	     ++type_index)
		config_app.alarm_triggers[type_index] =
			(alarm_trigger_cfg)DEFAULT_ALARM_TRIGGER;
	for (type_index = 0; type_index < NET_PARKIA_ALARM_TYPE_COUNT;
	     ++type_index)
		alarm_schedule_cfg_set_default(
			&config_app.alarm_schedules[type_index]);
	config_app.ftp_info = (ftp_info_cfg)DEFAULT_FTP_INFO;
	memset(config_app.webhooks, 0, sizeof(config_app.webhooks));
	config_app.webhook_count = 0;
	config_app.thermal = (thermal_settings_cfg)DEFAULT_THERMAL_SETTINGS;
	config_app.image = (image_settings_cfg)DEFAULT_IMAGE_SETTINGS;
	config_app.storage = (storage_volume_cfg)DEFAULT_STORAGE_VOLUME;
	config_app.log_config = (log_cfg)DEFAULT_LOG_CONFIG;
	config_app.networks[0] = (network_info_cfg)DEFAULT_NETWORK_ITEM;
	config_app.network_count = 1;

	if (config_set_time_info(&config_app.time_info) != 0)
		return -1;
	if (config_set_ntp_server(&config_app.ntp_server) != 0)
		return -1;
	if (config_set_port_info(&config_app.port_info) != 0)
		return -1;
	if (config_set_network(config_app.networks[0].id,
			       &config_app.networks[0]) != 0)
		return -1;
	if (config_set_intrusion_alarm(&config_app.intrusion_alarm) != 0)
		return -1;
	if (config_set_high_temp_alarm(&config_app.high_temp_alarm) != 0)
		return -1;
	if (config_set_temp_detect_alarm(&config_app.temp_detect_alarm) != 0)
		return -1;
	for (type_index = 0; type_index < NET_PARKIA_ALARM_TYPE_COUNT;
	     ++type_index) {
		if (config_set_alarm_trigger(
			    type_index + NET_PARKIA_ALARM_TYPE_FIRST,
			    &config_app.alarm_triggers[type_index]) != 0)
			return -1;
		if (config_set_alarm_schedule(
			    type_index + NET_PARKIA_ALARM_TYPE_FIRST,
			    &config_app.alarm_schedules[type_index]) != 0)
			return -1;
	}
	if (config_set_ftp_info(&config_app.ftp_info) != 0 ||
	    config_set_webhooks(NULL, 0) != 0)
		return -1;
	if (config_set_log(&config_app.log_config) != 0)
		return -1;
	if (config_set_storage_volume(&config_app.storage) != 0)
		return -1;

	config_sync_runtime();
	LOGI("factory reset complete (seal/hsi/recipe preserved)");
	return 0;
}

seal_param_cfg *config_get_seal_param(void)
{
	return &config_app.seal_param;
}

int config_set_seal_param(const seal_param_cfg *seal)
{
	if (!seal)
		return -1;
	config_app.seal_param = *seal;
	return config_save_and_sync(NET_CFG_SEAL_PATH, &config_app.seal_param,
				    stor_seal_fields,
				    CFG_FIELD_COUNT(stor_seal_fields));
}

port_info_cfg *config_get_port_info(void)
{
	return &config_app.port_info;
}

int config_set_port_info(const port_info_cfg *info)
{
	if (!info)
		return -1;
	config_app.port_info = *info;
	if (config_save_and_sync(NET_CFG_PORT_PATH, &config_app.port_info,
				 stor_port_fields,
				 CFG_FIELD_COUNT(stor_port_fields)) != 0)
		return -1;
	main_process_request_task(NET_TASK_HTTP_REBIND);
	return 0;
}

/* ---------- Alarm persistence ---------- */

static void load_webhook_cfg(void)
{
	memset(config_app.webhooks, 0, sizeof(config_app.webhooks));
	config_app.webhook_count = 0;
	if (load_array_cfg(NET_CFG_WEBHOOK_PATH, config_app.webhooks,
			   NET_MAX_WEBHOOKS, sizeof(webhook_info_cfg),
			   stor_webhook_fields,
			   CFG_FIELD_COUNT(stor_webhook_fields),
			   &config_app.webhook_count) != 0) {
		memset(config_app.webhooks, 0, sizeof(config_app.webhooks));
		config_app.webhook_count = 0;
	}
}

static void load_alarms(void)
{
	static const char *const trigger_paths[NET_PARKIA_ALARM_TYPE_COUNT] = {
		NET_CFG_ALARM_TRIGGER_INTRUSION_PATH,
		NET_CFG_ALARM_TRIGGER_HIGH_TEMP_PATH,
		NET_CFG_ALARM_TRIGGER_TEMP_DETECT_PATH,
	};
	static const char *const schedule_paths[NET_PARKIA_ALARM_TYPE_COUNT] = {
		NET_CFG_ALARM_SCHEDULE_INTRUSION_PATH,
		NET_CFG_ALARM_SCHEDULE_HIGH_TEMP_PATH,
		NET_CFG_ALARM_SCHEDULE_TEMP_DETECT_PATH,
	};
	alarm_trigger_cfg legacy_trigger = (alarm_trigger_cfg)DEFAULT_ALARM_TRIGGER;
	legacy_record_config_cfg legacy_record = { 30 };
	int legacy_trigger_loaded = 0;
	int legacy_record_loaded = 0;
	int i;

	migrate_renamed_cfg("/etc/cfg/alarm/body_temp.json",
			    NET_CFG_ALARM_TEMP_DETECT_PATH);
	migrate_renamed_cfg("/etc/cfg/alarm/trigger_body_temp.json",
			    NET_CFG_ALARM_TRIGGER_TEMP_DETECT_PATH);
	migrate_renamed_cfg("/etc/cfg/alarm/schedule_body_temp.json",
			    NET_CFG_ALARM_SCHEDULE_TEMP_DETECT_PATH);

	if (cfg_load_file(NET_CFG_RECORD_CONFIG_PATH, &legacy_record,
			  stor_legacy_record_fields,
			  CFG_FIELD_COUNT(stor_legacy_record_fields)) == 0 &&
	    (legacy_record.record_duration_sec == 10 ||
	     legacy_record.record_duration_sec == 30 ||
	     legacy_record.record_duration_sec == 60)) {
		legacy_record_loaded = 1;
		config_app.intrusion_alarm.record_duration_sec =
			legacy_record.record_duration_sec;
		config_app.high_temp_alarm.record_duration_sec =
			legacy_record.record_duration_sec;
	}

	cfg_load_file(NET_CFG_ALARM_INTRUSION_PATH, &config_app.intrusion_alarm,
		      stor_intrusion_alarm_fields,
		      CFG_FIELD_COUNT(stor_intrusion_alarm_fields));
	cfg_load_file(NET_CFG_ALARM_HIGH_TEMP_PATH, &config_app.high_temp_alarm,
		      stor_high_temp_alarm_fields,
		      CFG_FIELD_COUNT(stor_high_temp_alarm_fields));
	cfg_load_file(NET_CFG_ALARM_TEMP_DETECT_PATH, &config_app.temp_detect_alarm,
		      stor_temp_detect_alarm_fields,
		      CFG_FIELD_COUNT(stor_temp_detect_alarm_fields));
	if (config_app.intrusion_alarm.record_duration_sec != 30 &&
	    config_app.intrusion_alarm.record_duration_sec != 60)
		config_app.intrusion_alarm.record_duration_sec = 30;
	if (config_app.high_temp_alarm.record_duration_sec != 30 &&
	    config_app.high_temp_alarm.record_duration_sec != 60)
		config_app.high_temp_alarm.record_duration_sec = 30;
	if (config_app.temp_detect_alarm.sensitivity < NET_ALARM_SENSITIVITY_LOW ||
	    config_app.temp_detect_alarm.sensitivity > NET_ALARM_SENSITIVITY_HIGH)
		config_app.temp_detect_alarm.sensitivity = NET_ALARM_SENSITIVITY_MID;
	if (legacy_record_loaded &&
	    cfg_save_file(NET_CFG_ALARM_INTRUSION_PATH,
			  &config_app.intrusion_alarm,
			  stor_intrusion_alarm_fields,
			  CFG_FIELD_COUNT(stor_intrusion_alarm_fields)) == 0 &&
	    cfg_save_file(NET_CFG_ALARM_HIGH_TEMP_PATH,
			  &config_app.high_temp_alarm,
			  stor_high_temp_alarm_fields,
			  CFG_FIELD_COUNT(stor_high_temp_alarm_fields)) == 0)
		remove(NET_CFG_RECORD_CONFIG_PATH);

	if (cfg_load_file(NET_CFG_ALARM_TRIGGER_PATH, &legacy_trigger,
			  stor_alarm_trigger_fields,
			  CFG_FIELD_COUNT(stor_alarm_trigger_fields)) == 0) {
		legacy_trigger_loaded = 1;
		for (i = 0; i < NET_PARKIA_ALARM_TYPE_COUNT; ++i)
			config_app.alarm_triggers[i] = legacy_trigger;
	}
	for (i = 0; i < NET_PARKIA_ALARM_TYPE_COUNT; ++i)
		cfg_load_file(trigger_paths[i], &config_app.alarm_triggers[i],
			      stor_alarm_trigger_fields,
			      CFG_FIELD_COUNT(stor_alarm_trigger_fields));
	for (i = 0; i < NET_PARKIA_ALARM_TYPE_COUNT; ++i)
		cfg_load_file(schedule_paths[i], &config_app.alarm_schedules[i],
			      stor_alarm_schedule_fields,
			      CFG_FIELD_COUNT(stor_alarm_schedule_fields));
	if (legacy_trigger_loaded) {
		int migrated = 1;

		for (i = 0; i < NET_PARKIA_ALARM_TYPE_COUNT; ++i) {
			if (cfg_save_file(
				    trigger_paths[i],
				    &config_app.alarm_triggers[i],
				    stor_alarm_trigger_fields,
				    CFG_FIELD_COUNT(stor_alarm_trigger_fields)) != 0)
				migrated = 0;
		}
		if (migrated)
			remove(NET_CFG_ALARM_TRIGGER_PATH);
	}

	cfg_load_file(NET_CFG_FTP_PATH, &config_app.ftp_info,
		      stor_ftp_info_fields, CFG_FIELD_COUNT(stor_ftp_info_fields));
	load_webhook_cfg();
}

intrusion_alarm_cfg *config_get_intrusion_alarm(void)
{
	return &config_app.intrusion_alarm;
}

int config_set_intrusion_alarm(const intrusion_alarm_cfg *cfg)
{
	if (!cfg)
		return -1;
	config_app.intrusion_alarm = *cfg;
	return config_save_and_sync(NET_CFG_ALARM_INTRUSION_PATH,
				    &config_app.intrusion_alarm,
				    stor_intrusion_alarm_fields,
				    CFG_FIELD_COUNT(stor_intrusion_alarm_fields));
}

high_temp_alarm_cfg *config_get_high_temp_alarm(void)
{
	return &config_app.high_temp_alarm;
}

int config_set_high_temp_alarm(const high_temp_alarm_cfg *cfg)
{
	if (!cfg)
		return -1;
	config_app.high_temp_alarm = *cfg;
	return config_save_and_sync(NET_CFG_ALARM_HIGH_TEMP_PATH,
				    &config_app.high_temp_alarm,
				    stor_high_temp_alarm_fields,
				    CFG_FIELD_COUNT(stor_high_temp_alarm_fields));
}

temp_detect_alarm_cfg *config_get_temp_detect_alarm(void)
{
	return &config_app.temp_detect_alarm;
}

int config_set_temp_detect_alarm(const temp_detect_alarm_cfg *cfg)
{
	if (!cfg)
		return -1;
	config_app.temp_detect_alarm = *cfg;
	return config_save_and_sync(NET_CFG_ALARM_TEMP_DETECT_PATH,
				    &config_app.temp_detect_alarm,
				    stor_temp_detect_alarm_fields,
				    CFG_FIELD_COUNT(stor_temp_detect_alarm_fields));
}

alarm_trigger_cfg *config_get_alarm_trigger(int type)
{
	int index = net_alarm_type_index(type);

	return index >= 0 ? &config_app.alarm_triggers[index] : NULL;
}

int config_set_alarm_trigger(int type, const alarm_trigger_cfg *cfg)
{
	static const char *const paths[NET_PARKIA_ALARM_TYPE_COUNT] = {
		NET_CFG_ALARM_TRIGGER_INTRUSION_PATH,
		NET_CFG_ALARM_TRIGGER_HIGH_TEMP_PATH,
		NET_CFG_ALARM_TRIGGER_TEMP_DETECT_PATH,
	};
	int index = net_alarm_type_index(type);

	if (!cfg || index < 0)
		return -1;
	config_app.alarm_triggers[index] = *cfg;
	return config_save_and_sync(paths[index],
				    &config_app.alarm_triggers[index],
				    stor_alarm_trigger_fields,
				    CFG_FIELD_COUNT(stor_alarm_trigger_fields));
}

alarm_schedule_cfg *config_get_alarm_schedule(int type)
{
	int index = net_alarm_type_index(type);

	return index >= 0 ? &config_app.alarm_schedules[index] : NULL;
}

int config_set_alarm_schedule(int type, const alarm_schedule_cfg *cfg)
{
	static const char *const paths[NET_PARKIA_ALARM_TYPE_COUNT] = {
		NET_CFG_ALARM_SCHEDULE_INTRUSION_PATH,
		NET_CFG_ALARM_SCHEDULE_HIGH_TEMP_PATH,
		NET_CFG_ALARM_SCHEDULE_TEMP_DETECT_PATH,
	};
	int index = net_alarm_type_index(type);
	const alarm_schedule_t *runtime;
	int day;
	int periods = 0;

	if (!cfg || index < 0)
		return -1;
	config_app.alarm_schedules[index] = *cfg;
	/*
	 * alarm_monitor decides whether to run a check from
	 * g_config.alarm_schedules. config_save_and_sync must refresh that
	 * runtime copy, not only the JSON on disk.
	 */
	if (config_save_and_sync(paths[index],
				 &config_app.alarm_schedules[index],
				 stor_alarm_schedule_fields,
				 CFG_FIELD_COUNT(stor_alarm_schedule_fields)) != 0)
		return -1;

	runtime = &g_config.alarm_schedules[index];
	for (day = 0; day < runtime->day_count && day < NET_WEEKDAY_COUNT; ++day)
		periods += runtime->days[day].period_count;
	LOGI("alarm schedule type=%d applied to g_config (%d days, %d periods)",
	     type, runtime->day_count, periods);
	return 0;
}

ftp_info_cfg *config_get_ftp_info(void)
{
	return &config_app.ftp_info;
}

int config_set_ftp_info(const ftp_info_cfg *cfg)
{
	if (!cfg)
		return -1;
	config_app.ftp_info = *cfg;
	return config_save_and_sync(NET_CFG_FTP_PATH, &config_app.ftp_info,
				    stor_ftp_info_fields,
				    CFG_FIELD_COUNT(stor_ftp_info_fields));
}

webhook_info_cfg *config_get_webhooks(int *count)
{
	if (count)
		*count = config_app.webhook_count;
	return config_app.webhooks;
}

int config_set_webhooks(const webhook_info_cfg *items, int count)
{
	int i;

	if (count < 0 || count > NET_MAX_WEBHOOKS)
		return -1;
	if (count > 0 && !items)
		return -1;

	memset(config_app.webhooks, 0, sizeof(config_app.webhooks));
	for (i = 0; i < count; i++) {
		snprintf(config_app.webhooks[i].url,
			 sizeof(config_app.webhooks[i].url), "%s",
			 items[i].url);
		config_app.webhooks[i].id = items[i].id;
	}
	config_app.webhook_count = count;
	if (save_array_cfg(NET_CFG_WEBHOOK_PATH, config_app.webhooks,
			   config_app.webhook_count, sizeof(webhook_info_cfg),
			   stor_webhook_fields,
			   CFG_FIELD_COUNT(stor_webhook_fields)) != 0)
		return -1;
	config_sync_runtime();
	return 0;
}

thermal_settings_cfg *config_get_thermal_settings(void)
{
	return &config_app.thermal;
}

int config_set_thermal_settings(const thermal_settings_cfg *cfg)
{
	int ret;

	if (!cfg)
		return -1;
	config_app.thermal = *cfg;
	ret = config_save_and_sync(NET_CFG_THERMAL_PATH, &config_app.thermal,
				   stor_thermal_fields,
				   CFG_FIELD_COUNT(stor_thermal_fields));
	if (ret == 0)
		thermal_provider_apply_thermal_settings();
	return ret;
}

image_settings_cfg *config_get_image_settings(void)
{
	return &config_app.image;
}

int config_set_image_settings(const image_settings_cfg *cfg)
{
	int ret;

	if (!cfg)
		return -1;
	config_app.image = *cfg;
	ret = config_save_and_sync(NET_CFG_IMAGE_PATH, &config_app.image,
				   stor_image_fields,
				   CFG_FIELD_COUNT(stor_image_fields));
	if (ret == 0)
		thermal_provider_apply_image_settings();
	return ret;
}

storage_volume_cfg *config_get_storage_volume(void)
{
	return &config_app.storage;
}

int config_set_storage_volume(const storage_volume_cfg *cfg)
{
	if (!cfg)
		return -1;
	config_app.storage = *cfg;
	config_app.storage.id = NET_STORAGE_VOLUME_ID;
	if (config_app.storage.attr != NET_STORAGE_ATTR_RW &&
	    config_app.storage.attr != NET_STORAGE_ATTR_READONLY)
		config_app.storage.attr = NET_STORAGE_ATTR_RW;
	return config_save_and_sync(NET_CFG_STORAGE_PATH, &config_app.storage,
				    stor_storage_fields,
				    CFG_FIELD_COUNT(stor_storage_fields));
}

log_cfg *config_get_log(void)
{
	return &config_app.log_config;
}

int config_set_log(const log_cfg *cfg)
{
	if (!cfg)
		return -1;
	config_app.log_config = *cfg;
	if (cfg_save_file(NET_CFG_LOG_PATH, &config_app.log_config,
			  stor_log_config_fields,
			  CFG_FIELD_COUNT(stor_log_config_fields)) != 0)
		return -1;
	apply_log_config();
	return 0;
}

