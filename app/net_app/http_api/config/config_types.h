#ifndef NET_APP_CONFIG_TYPES_H
#define NET_APP_CONFIG_TYPES_H

#include "net_common/net_common.h"

/*
 * Persisted config objects. Define fields here; do not typedef runtime *_t.
 * g_config may add live-only members independently of these structs.
 */

typedef struct hsi_info_cfg {
	char name[NET_LEN_128];
	char model[NET_LEN_128];
	char spec[NET_LEN_128];
	char serial_no[NET_LEN_16];
	char id[NET_LEN_32];
	char firmware_name[NET_LEN_128];
	char firmware_version[NET_LEN_16];
	char manufacture_date[32];
} hsi_info_cfg;

typedef struct time_info_cfg {
	int time_mode; /* net_enum_time_mode_t: 0=LOCAL, 1=NTP */
	char local_time[64];
	char time_zone[32];
} time_info_cfg;

typedef struct ntp_info_cfg {
	char host_name[NET_LEN_128];
	int port_no;
	int syn_interval;
} ntp_info_cfg;

typedef struct port_info_cfg {
	int http_port_no;
	int rtsp_port_no;
	int rtp_port_no;
} port_info_cfg;

typedef struct network_info_cfg {
	int id;
	char name[NET_LEN_32];
	char ip[NET_LEN_64];
	char netmask[NET_LEN_64];
	int dhcp;
	char gateway[NET_MAX_ARRAY][NET_LEN_64];
	int gateway_count;
	char dns[NET_MAX_ARRAY][NET_LEN_64];
	int dns_count;
} network_info_cfg;

/* From oem.json (Product_Company / Product_Brand / Language_DefaultLanguage). */
typedef struct recipe_info_cfg {
	char company[NET_LEN_128];
	char brand[NET_LEN_128];
	char language[NET_LEN_32];
} recipe_info_cfg;

typedef struct seal_param_cfg {
	int sealed;
} seal_param_cfg;

typedef struct alarm_region_point_cfg {
	int x;
	int y;
} alarm_region_point_cfg;

typedef struct alarm_region_cfg {
	int id;
	int point_count;
	alarm_region_point_cfg points[NET_MAX_MARKER_POINTS];
} alarm_region_cfg;

typedef struct intrusion_alarm_cfg {
	int enabled;
	int no_repeat_minutes;
	int sensitivity;
	int record_duration_sec;
	int region_count;
	alarm_region_cfg region[NET_MAX_ALARM_REGIONS];
} intrusion_alarm_cfg;

typedef struct high_temp_alarm_cfg {
	int enabled;
	int no_repeat_minutes;
	float alarm_temp;
	int record_duration_sec;
	int region_count;
	alarm_region_cfg region[NET_MAX_ALARM_REGIONS];
} high_temp_alarm_cfg;

typedef struct temp_detect_alarm_cfg {
	int enabled;
	int sensitivity;
	int region_count;
	alarm_region_cfg region[NET_MAX_ALARM_REGIONS];
} temp_detect_alarm_cfg;

typedef struct alarm_trigger_cfg {
	int trigger_ftp_enabled;
	int trigger_webhook_enabled;
	int trigger_record_enabled;
} alarm_trigger_cfg;

typedef struct alarm_period_cfg {
	char start_time[16];
	char end_time[16];
} alarm_period_cfg;

typedef struct alarm_day_cfg {
	net_enum_weekday_t weekday;
	int period_count;
	alarm_period_cfg periods[NET_ALARM_SCHEDULE_MAX_PERIODS];
} alarm_day_cfg;

typedef struct alarm_schedule_cfg {
	int day_count;
	alarm_day_cfg days[NET_WEEKDAY_COUNT];
} alarm_schedule_cfg;

typedef struct ftp_info_cfg {
	int use_ssl;
	char ip[NET_LEN_64];
	int port_no;
	char user_name[NET_LEN_64];
	char pwd[NET_LEN_128];
	int enable_annoy;
	char path_template[NET_LEN_128];
} ftp_info_cfg;

typedef struct webhook_info_cfg {
	char url[256];
	int id;
} webhook_info_cfg;

typedef struct thermal_settings_cfg {
	int shutter_mode;
	int shutter_interval_min;
	int range_id;
	float emissivity;
	float distance;
	float refl_temp;
	float atm_temp;
	float rel_humidity;
	int temp_unit;
	int distance_unit;
	int color_dist;
	int palette_ref_no;
	int palette_inverted;
	int palette_color_count;
	int palette_colors[NET_MAX_PALETTE_COLORS];
	int gain_mode;
	float gain_max;
	float gain_min;
	int gain_fixed_span;
	float gain_span;
} thermal_settings_cfg;

typedef struct image_settings_cfg {
	int flip_mode;
	int rotation;
	int contrast;
	int brightness;
	int dde_enable;
	int dde_value;
} image_settings_cfg;

typedef struct storage_volume_cfg {
	int id;
	char name[NET_STORAGE_NAME_MAX];
	int attr; /* 0=rw, 1=readonly */
	int recycling;
} storage_volume_cfg;

typedef struct log_cfg {
	int enabled;
	int level;
	int max_file_size;
	char file_path[NET_LEN_128];
} log_cfg;

#endif
