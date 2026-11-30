#ifndef NET_APP_NET_COMMON_H
#define NET_APP_NET_COMMON_H

#include "net_enums.h"
#include "db_context.h"
#include "libs/storage/sd_card.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NET_APP_NAME "net_app"
#define NET_APP_VERSION "1.0.0.0"
#define NET_LEN_16 16
#define NET_LEN_32 32
#define NET_LEN_48 48
#define NET_LEN_64 64
#define NET_LEN_128 128
#define NET_MAX_NETWORKS 4
#define NET_MAX_STREAMS 4
#define NET_MAX_ARRAY 4
#define NET_MAX_WEBHOOKS 3
#define NET_MAX_ALARM_REGIONS 1
#define NET_MAX_MARKER_POINTS 10

#define NET_CFG_DIR "/etc/cfg"
#define NET_TMP_DIR "/tmp/net_app"
#define NET_UPGRADE_DIR "/tmp/net_app/system/device_upgrade"
#define NET_APP_SLOT_ROOT "/userdata/parkia"
#define NET_APP_DIR "/userdata/parkia/app"
#define NET_APP_BACKUP_DIR "/userdata/parkia/backup"
#define NET_APP_STAGING_DIR "/userdata/parkia/staging"
#define NET_ALARM_RECORD_DIR SD_CARD_MOUNT_DIR
/* Published by sd_card_mount_rw(); lives on the SD card itself. */
#define NET_ALARM_RECORD_READY_FLAG SD_CARD_READY_FLAG
#define NET_SD_DEV SD_CARD_DEV
#define NET_SD_DEV_WHOLE SD_CARD_DEV_WHOLE
#define NET_SD_FORMAT_ERROR SD_CARD_FORMAT_ERROR
#define NET_STORAGE_NAME_MAX SD_CARD_NAME_MAX
#define NET_STORAGE_VOLUME_ID SD_CARD_VOLUME_ID
#define NET_STORAGE_FORMAT_ALL 255
#define NET_STORAGE_ALARM_PAGE_MAX 200
#define NET_ALARM_CHANNEL_ID 101
#define ALARM_SAMPLE_QUEUE_MAX 60
/* Longest MP4 pre-roll. High temp always uses this split:
 * [T - PRE_ROLL, T + (record_duration_sec - PRE_ROLL)].
 * Intrusion pre-roll is the age of the locked background, at most this long,
 * so the file and data.json both start on that frame.
 */
#define ALARM_RECORD_PRE_ROLL_SEC 10
/* Holly-aligned static web root (sibling module app/www → /var/www). */
#define NET_WEB_ROOT "/var/www"

#define NET_DEFAULT_HTTP_PORT 80
#define NET_DEFAULT_RTSP_PORT 554
#define NET_DEFAULT_RTP_PORT 8001
#define NET_DEFAULT_WEBRTC_PORT 8555

#define ZLM_HTTP_PORT 8080
#define ZLM_RTC_PORT 8555

typedef struct hsi_info_t {
	char name[NET_LEN_128];
	char model[NET_LEN_128];
	char spec[NET_LEN_128];
	char serial_no[NET_LEN_16];
	char id[NET_LEN_32];
	char brand[NET_LEN_32];
	char company[NET_LEN_64];
	char firmware_name[NET_LEN_128];
	char firmware_version[NET_LEN_16];
	char manufacture_date[32];
} hsi_info_t;

typedef struct time_info_t {
	int time_mode; /* net_enum_time_mode_t: 0=LOCAL, 1=NTP */
	char local_time[64];
	char time_zone[32];
} time_info_t;

typedef struct ntp_info_t {
	char host_name[NET_LEN_128];
	int port_no;
	int syn_interval;
} ntp_info_t;

typedef struct network_info_t {
	int id;
	char name[NET_LEN_32];
	char ip[NET_LEN_64];
	char netmask[NET_LEN_64];
	int dhcp;
	char gateway[NET_MAX_ARRAY][NET_LEN_64];
	int gateway_count;
	char dns[NET_MAX_ARRAY][NET_LEN_64];
	int dns_count;
} network_info_t;

typedef struct port_info_t {
	int http_port_no;
	int rtsp_port_no;
	int rtp_port_no;
} port_info_t;

typedef struct stream_info_t {
	int id;
	char codec_type[16];
	int bit_rate;
	int width;
	int height;
	int max_frame_rate;
	int disable_skip;
	int enable_rc;
	int gop_size;
	int h264_profile;
	int initial_qp;
	int maximum_qp;
	char quality_control_type[16];
	int connection_count;
} stream_info_t;

typedef struct net_global_temps_t {
	int valid;
	float min_c;
	float max_c;
	/* Pixel in the preview after flip/rotate, before encode scale. */
	int min_x;
	int min_y;
	int max_x;
	int max_y;
	int width;
	int height;
} net_global_temps_t;

typedef struct system_status_t {
	int streaming;
	int zlm_ready;
	/* Live radio role. -1 until wireless has seen the link. Not persisted. */
	int network_mode;
	volatile int exit_flag;
	/* Live frame min/max; video OSD reads via net_common_get_global_temps. */
	volatile int global_temp_valid;
	float global_min_c;
	float global_max_c;
	int global_min_x;
	int global_min_y;
	int global_max_x;
	int global_max_y;
	int global_frame_w;
	int global_frame_h;
} system_status_t;

typedef struct net_point_t {
	uint16_t x;
	uint16_t y;
} net_point_t;

typedef struct alarm_region_t {
	uint32_t id;
	int point_count;
	net_point_t points[NET_MAX_MARKER_POINTS];
} alarm_region_t;

typedef struct intrusion_alarm_t {
	int enabled;
	int no_repeat_minutes;
	int sensitivity;
	int record_duration_sec;
	int region_count;
	alarm_region_t region[NET_MAX_ALARM_REGIONS];
} intrusion_alarm_t;

typedef struct high_temp_alarm_t {
	int enabled;
	int no_repeat_minutes;
	float alarm_temp;
	int record_duration_sec;
	int region_count;
	alarm_region_t region[NET_MAX_ALARM_REGIONS];
} high_temp_alarm_t;

typedef struct temp_detect_alarm_t {
	int enabled;
	int sensitivity;
	int region_count;
	alarm_region_t region[NET_MAX_ALARM_REGIONS];
} temp_detect_alarm_t;

typedef struct alarm_trigger_t {
	int trigger_ftp_enabled;
	int trigger_webhook_enabled;
	int trigger_record_enabled;
} alarm_trigger_t;

#define NET_ALARM_SCHEDULE_MAX_PERIODS 8

typedef struct alarm_period_t {
	int start_sec;
	int end_sec;
} alarm_period_t;

typedef struct alarm_day_t {
	net_enum_weekday_t weekday;
	int period_count;
	alarm_period_t periods[NET_ALARM_SCHEDULE_MAX_PERIODS];
} alarm_day_t;

typedef struct alarm_schedule_t {
	int day_count;
	alarm_day_t days[NET_WEEKDAY_COUNT];
} alarm_schedule_t;

#define NET_PARKIA_ALARM_TYPE_FIRST 2
#define NET_PARKIA_ALARM_TYPE_LAST 4
#define NET_PARKIA_ALARM_TYPE_COUNT 3
#define ALARM_EVENT_MESSAGE_MAX 96

/* 1 Hz live sample. The ring keeps about a minute. intrusion / high_temp
 * data.json later keeps only the record window. temp_max is the high-temp
 * region maximum for that second. temp_detect data.json is the 10 minute
 * medians, not this ring. intrusion writes motion_level; high_temp /
 * temp_detect write temp_max.
 */
typedef struct alarm_sample {
	uint64_t timestamp_us;
	float temp_max;
	float temp_min;
	int motion_level; /* -1 when intrusion was not sampled this second */
} alarm_sample_t;

typedef struct alarm_sample_queue {
	alarm_sample_t samples[ALARM_SAMPLE_QUEUE_MAX];
	int head;
	int count;
} alarm_sample_queue_t;

/*
 * Runtime device identity for alarm_info.dev_info (Webhook / sqlite / RTP).
 * Not persisted. main_process writes it; alarm_transfer / alarm_store / rtp
 * only read it. ip prefers wlan0 IPv4 and falls back to usb0 when wlan0 has
 * none. RTP alarmer reads serial/name from g_config.hsi_info and
 * link_port / device_ip from here.
 */
typedef struct net_alarm_device_info {
	char ip[NET_LEN_64];
	uint16_t port_no;
	uint32_t channel_id;
} net_alarm_device_info_t;

/*
 * Webhook JSON alarm_info and sqlite info match the SDK type struct:
 *   intrusion: timestamp_us, dev_info, motion_level, message
 *   high_temp: timestamp_us, dev_info, temperature, threshold, message
 *   temp_detect: timestamp_us, dev_info, temperature, baseline, slope, message
 * Webhook envelope field order matches net_alarm_info: type, alarmer
 * (serial_no, device_name, link_port, device_ip), alarm_info, alarm_id.
 * JSON omits alarm_info_length and message_length. RTP body is the same
 * order with those lengths, 1-byte alignment, and UINT32 type / alarm_id.
 * alarm_info on the RTP wire includes dev_info.
 * record_duration_sec and video_path are internal and are not sent.
 * snapshot_path / data_path / data_samples are for local persistence only.
 * data.json sample objects: intrusion writes t_us+motion_level; high_temp
 * and temp_detect write t_us+max. intrusion / high_temp files keep samples
 * inside the MP4 window. High temp is [T-10s, T+(record_duration_sec-10)s].
 * Intrusion starts at the locked background and still lasts
 * record_duration_sec. An intrusion sample with motion_level < 0 is omitted:
 * the previous round marked those scores when its background was dropped.
 * temp_detect writes the round's 10 minute medians (region max), one point
 * per minute.
 */
typedef struct alarm_event {
	int64_t id;
	int type;
	uint64_t timestamp_us;
	int motion_level;
	float temperature;
	float threshold;
	float baseline;
	float slope;
	int record_duration_sec;
	/* Intrusion only. CLOCK_MONOTONIC of the locked background, and that
	 * frame's age in ms at trigger, capped at ALARM_RECORD_PRE_ROLL_SEC.
	 * Both stay 0 when this event has no locked background. */
	uint64_t background_mono_us;
	int pre_roll_ms;
	/* Planned recording file; empty when record linkage is off. */
	char video_path[NET_LEN_128];
	char snapshot_path[NET_LEN_128];
	char data_path[NET_LEN_128];
	char message[ALARM_EVENT_MESSAGE_MAX];
	int sample_count;
	alarm_sample_t data_samples[ALARM_SAMPLE_QUEUE_MAX];
} alarm_event_t;

typedef struct ftp_info_t {
	int use_ssl;
	char ip[NET_LEN_64];
	int port_no;
	char user_name[NET_LEN_64];
	char pwd[NET_LEN_128];
	int enable_annoy;
	char path_template[NET_LEN_128];
} ftp_info_t;

typedef struct webhook_info_t {
	char url[256];
	int id; /* monotonic; larger means written later */
} webhook_info_t;

/* Thermal settings; refl_temp / atm_temp are Kelvin on the wire (Volga). */
typedef struct thermal_settings_t {
	int shutter_mode; /* net_enum_shutter_mode_t */
	int shutter_interval_min;
	int range_id;
	float emissivity;
	float distance;
	float refl_temp;
	float atm_temp;
	float rel_humidity; /* 0~1 */
	int temp_unit; /* net_enum_temp_unit_t */
	int distance_unit; /* net_enum_distance_unit_t */
	int color_dist; /* net_enum_color_dist_type_t */
	int palette_ref_no;
	int palette_inverted;
	int palette_color_count; /* non-zero only for NET_CUSTOM_PALETTE */
	int palette_colors[NET_MAX_PALETTE_COLORS];
	int gain_mode; /* net_enum_gain_mode_t */
	float gain_max; /* Kelvin */
	float gain_min; /* Kelvin */
	int gain_fixed_span;
	float gain_span; /* Kelvin delta */
} thermal_settings_t;

typedef struct image_settings_t {
	int flip_mode; /* net_enum_image_flip_mode_t */
	int rotation; /* clockwise degrees: 0/90/180/270 (Parkia extension) */
	int contrast; /* 0~100 */
	int brightness; /* 0~100 */
	int dde_enable;
	int dde_value; /* 0~100 */
} image_settings_t;

typedef struct net_app_config_t {
	hsi_info_t hsi_info;
	time_info_t time_info;
	ntp_info_t ntp_server;
	port_info_t port_info;
	network_info_t networks[NET_MAX_NETWORKS];
	int network_count;
	stream_info_t streams[NET_MAX_STREAMS];
	int stream_count;
	intrusion_alarm_t intrusion_alarm;
	high_temp_alarm_t high_temp_alarm;
	temp_detect_alarm_t temp_detect_alarm;
	alarm_trigger_t alarm_triggers[NET_PARKIA_ALARM_TYPE_COUNT];
	alarm_schedule_t alarm_schedules[NET_PARKIA_ALARM_TYPE_COUNT];
	ftp_info_t ftp_info;
	webhook_info_t webhooks[NET_MAX_WEBHOOKS];
	int webhook_count;
	/*
	 * Webhooks displaced by newer ones. Not persisted. alarm_transfer POSTs
	 * webhook.removed to each entry, then drops that entry from the list.
	 */
	webhook_info_t removed_webhook[NET_MAX_WEBHOOKS];
	int removed_webhook_count;
	thermal_settings_t thermal;
	image_settings_t image;
	storage_volume_t storage;
} net_app_config_t;

/* Cube implements these members of net_enum_alarm_type. Others are invalid. */
static inline int net_alarm_type_valid(int type)
{
	switch (type) {
	case NET_ALARM_INTRUSION:
	case NET_ALARM_HIGH_TEMP:
	case NET_ALARM_TEMP_DETECT:
		return 1;
	default:
		return 0;
	}
}

static inline int net_alarm_type_index(int type)
{
	switch (type) {
	case NET_ALARM_INTRUSION:
		return 0;
	case NET_ALARM_HIGH_TEMP:
		return 1;
	case NET_ALARM_TEMP_DETECT:
		return 2;
	default:
		return -1;
	}
}

static inline const char *net_alarm_type_dir(int type)
{
	switch (type) {
	case NET_ALARM_INTRUSION:
		return "intrusion";
	case NET_ALARM_HIGH_TEMP:
		return "high_temp";
	case NET_ALARM_TEMP_DETECT:
		return "temp_detect";
	default:
		return "alarm";
	}
}

static inline int net_weekday_valid(int weekday)
{
	switch (weekday) {
	case NET_WEEKDAY_MONDAY:
	case NET_WEEKDAY_TUESDAY:
	case NET_WEEKDAY_WEDNESDAY:
	case NET_WEEKDAY_THURSDAY:
	case NET_WEEKDAY_FRIDAY:
	case NET_WEEKDAY_SATURDAY:
	case NET_WEEKDAY_SUNDAY:
		return 1;
	default:
		return 0;
	}
}

/* libc tm_wday: 0=Sunday … 6=Saturday. Invalid values stay invalid (0). */
static inline net_enum_weekday_t net_weekday_from_tm_wday(int tm_wday)
{
	switch (tm_wday) {
	case 0:
		return NET_WEEKDAY_SUNDAY;
	case 1:
		return NET_WEEKDAY_MONDAY;
	case 2:
		return NET_WEEKDAY_TUESDAY;
	case 3:
		return NET_WEEKDAY_WEDNESDAY;
	case 4:
		return NET_WEEKDAY_THURSDAY;
	case 5:
		return NET_WEEKDAY_FRIDAY;
	case 6:
		return NET_WEEKDAY_SATURDAY;
	case 7:
		return NET_WEEKDAY_SUNDAY;
	default:
		return NET_WEEKDAY_SUNDAY;
	}
}

extern net_app_config_t g_config;
extern system_status_t g_system_status;
extern net_alarm_device_info_t g_dev_info;

void alarm_sample_queue_push(const alarm_sample_t *sample);
int alarm_sample_queue_copy(alarm_sample_t *out, int max_count);
/* Mark motion_level as not sampled. Temperature fields stay.
 * Used when an intrusion round ends so the next data.json cannot
 * keep scores taken against the previous background. */
void alarm_sample_queue_clear_motion(void);

/*
 * The one intrusion JPEG. A higher motion score replaces it.
 * alarm_best_frame_arm() keeps only frames inside [start_us, end_us].
 * alarm_best_frame_take() copies it out and clears the slot. Caller frees
 * *out_jpeg. A JPEG larger than this is ignored.
 */
#define ALARM_MOTION_FRAME_MAX_BYTES (256U * 1024U)

/* Raw background locked for the latest intrusion. put() replaces the previous
 * frame. take() hands ownership to the caller. */
void alarm_background_raw_put(uint16_t *raw, size_t count, int width, int height);
int alarm_background_raw_take(uint16_t **out, size_t *count, int *width,
			      int *height);
void alarm_background_raw_clear(void);

void alarm_best_frame_arm(uint64_t start_us, uint64_t end_us);
void alarm_best_frame_offer(int motion, uint64_t timestamp_us,
			    const void *jpeg, size_t len);
int alarm_best_frame_take(unsigned char **out_jpeg, size_t *out_len,
			  int *motion);
/* Drop an unarmed pre-roll JPEG when the background series resets; leaves an
 * active armed recording window untouched. */
void alarm_best_frame_clear_unarmed(void);

/* Boot lifecycle (config_manager.c). main.c must not include config_manager.h. */
int config_init(void);
void config_uninit(void);

void net_common_set_runtime_defaults(void);

/* Live frame min/max in Celsius plus extrema pixels. get returns 0 if none. */
void net_common_set_global_temps(const net_global_temps_t *temps);
int net_common_get_global_temps(net_global_temps_t *temps);

/*
 * True while sd_card publishes the record volume as usable. Without a
 * mounted card the flag cannot exist, so the underlying eMMC directory
 * is never mistaken for storage.
 */
int net_record_dir_ready(void);

/*
 * SD format queue, one entry. BEGIN moves the state to FORMAT and rejects
 * new CLAIMs. A CLAIM taken while IDLE stays until RELEASE; a delayed
 * data.json keeps that same claim. WAIT uses CLOCK_MONOTONIC. GET returns
 * net_enum_storage_gate_state_t. An open MP4 is not claimed; umount waits.
 * CLAIM returns -1 while FORMAT. WAIT returns -1 on timeout.
 */
int net_storage_gate(net_enum_storage_gate_op_t op, int timeout_ms);

void net_alarm_schedule_set_default(alarm_schedule_t *schedule);

/* Polygon helpers for alarm region. A region with fewer than 3 points is ignored. */
int net_alarm_region_usable(const alarm_region_t *region);
int net_alarm_region_count_usable(const alarm_region_t *regions, int count);
int net_point_in_polygon(int x, int y, const net_point_t *points, int count);
int net_point_in_regions(int x, int y, const alarm_region_t *regions, int count);

#ifdef __cplusplus
}
#endif

#endif
