#ifndef NET_APP_NET_ENUMS_H
#define NET_APP_NET_ENUMS_H

typedef enum net_enum_time_mode {
	NET_TIME_MODE_LOCAL = 0,
	NET_TIME_MODE_NTP = 1
} net_enum_time_mode_t;

typedef enum net_enum_task_type {
	NET_TASK_NONE = 0,
	NET_TASK_NTP_SYNC = 1 << 0,
	NET_TASK_DEVICE_RESTART = 1 << 1,
	NET_TASK_ALARM_FTP_UPLOAD = 1 << 2,
	NET_TASK_ALARM_WEBHOOK = 1 << 3,
	NET_TASK_ALARM_RECORD = 1 << 4,
	NET_TASK_HTTP_REBIND = 1 << 5
} net_enum_task_type_t;

typedef enum net_enum_alarm_sensitivity {
	NET_ALARM_SENSITIVITY_LOW = 0,
	NET_ALARM_SENSITIVITY_MID = 1,
	NET_ALARM_SENSITIVITY_HIGH = 2
} net_enum_alarm_sensitivity_t;

typedef enum net_enum_alarm_type {
	NET_ALARM_THERMAL_TEMP = 1,
	NET_ALARM_INTRUSION = 2,
	NET_ALARM_HIGH_TEMP = 3,
	NET_ALARM_TEMP_DETECT = 4
} net_enum_alarm_type_t;

typedef enum net_enum_storage_status {
	/* /dev/mmcblk0p1 已挂到 /userdata/parkia/record */
	NET_STORAGE_STATUS_NORMAL = 0,
	/* 有块设备，但 mount -t vfat 失败（没分区、不是 FAT） */
	NET_STORAGE_STATUS_UNFORMATTED = 1,
	/* 有卡但异常：意外变成只读、读写失败、格式化失败 */
	NET_STORAGE_STATUS_ERROR = 2
} net_enum_storage_status_t;

typedef enum net_enum_storage_attr {
	NET_STORAGE_ATTR_RW = 0, /* 可读写 */
	NET_STORAGE_ATTR_READONLY = 1 /* 只读 */
} net_enum_storage_attr_t;

typedef enum net_enum_storage_format_status {
	NET_STORAGE_FORMAT_IN_PROGRESS = 0,
	NET_STORAGE_FORMAT_FINISHED = 1,
	NET_STORAGE_FORMAT_ERROR = 2,
	NET_STORAGE_FORMAT_INTERRUPTED = 3
} net_enum_storage_format_status_t;

/* Format queue. IDLE accepts new claims; FORMAT rejects them. */
typedef enum net_enum_storage_gate_state {
	NET_STORAGE_GATE_IDLE = 0,
	NET_STORAGE_GATE_FORMAT = 1
} net_enum_storage_gate_state_t;

/* Argument of net_storage_gate(). WAIT is the only op that reads timeout_ms. */
typedef enum net_enum_storage_gate_op {
	NET_STORAGE_GATE_CLAIM = 0,
	NET_STORAGE_GATE_RELEASE = 1,
	NET_STORAGE_GATE_BEGIN = 2,
	NET_STORAGE_GATE_END = 3,
	NET_STORAGE_GATE_WAIT = 4,
	NET_STORAGE_GATE_GET = 5
} net_enum_storage_gate_op_t;

/* Wire value of alarm_schedule.days[].weekday. */
typedef enum net_enum_weekday {
	NET_WEEKDAY_MONDAY = 1,
	NET_WEEKDAY_TUESDAY = 2,
	NET_WEEKDAY_WEDNESDAY = 3,
	NET_WEEKDAY_THURSDAY = 4,
	NET_WEEKDAY_FRIDAY = 5,
	NET_WEEKDAY_SATURDAY = 6,
	NET_WEEKDAY_SUNDAY = 7
} net_enum_weekday_t;

#define NET_WEEKDAY_COUNT 7

/* Live radio role. Not a persisted setting. */
typedef enum net_enum_network_mode {
	NET_NETWORK_MODE_AP = 0,
	NET_NETWORK_MODE_STA = 1
} net_enum_network_mode_t;

typedef enum net_enum_network_state {
	NET_NETWORK_STATE_OFFLINE = 0,
	NET_NETWORK_STATE_ONLINE = 1
} net_enum_network_state_t;

typedef enum net_enum_wifi_band {
	NET_WIFI_BAND_2_4G = 0,
	NET_WIFI_BAND_5G = 1
} net_enum_wifi_band_t;

/* Wi-Fi security enum values (shared with main_app). */
typedef enum net_enum_wifi_security {
	NET_WIFI_SEC_OPEN = 0,
	NET_WIFI_SEC_WPA2_PSK = 1,
	NET_WIFI_SEC_WPA3_SAE = 2,
	NET_WIFI_SEC_WPA2_WPA3_MIXED = 3
} net_enum_wifi_security_t;

/* Thermal source behind net_app; drives www capability gating. */
typedef enum net_enum_thermal_source {
	NET_THERMAL_SOURCE_UVC = 0,
	NET_THERMAL_SOURCE_LANTERN = 1
} net_enum_thermal_source_t;

typedef enum net_enum_shutter_mode {
	NET_SHUTTER_AUTOMATIC = 0,
	NET_SHUTTER_MANUAL = 1
} net_enum_shutter_mode_t;

typedef enum net_enum_image_flip_mode {
	NET_IMAGE_FLIP_NONE = 0,
	NET_IMAGE_FLIP_UP_DOWN = 1,
	NET_IMAGE_FLIP_LEFT_RIGHT = 2,
	NET_IMAGE_FLIP_CENTER = 3
} net_enum_image_flip_mode_t;

typedef enum net_enum_temp_unit {
	NET_TEMP_UNIT_CELSIUS = 0,
	NET_TEMP_UNIT_KELVIN = 1,
	NET_TEMP_UNIT_FAHRENHEIT = 2
} net_enum_temp_unit_t;

typedef enum net_enum_distance_unit {
	NET_DISTANCE_UNIT_METER = 0,
	NET_DISTANCE_UNIT_FEET = 1
} net_enum_distance_unit_t;

/* Color distribution. Values match IRtek UVC SDK uvc_enum_color_dist_type. */
typedef enum net_enum_color_dist_type {
	NET_THERMAL_T_TWB = 1,
	NET_THERMAL_TEMP_LINEAR = 2,
	NET_THERMAL_AD_LINEAR = 3
} net_enum_color_dist_type_t;

/* Temperature span. Values match IRtek UVC SDK uvc_enum_thermal_gain_mode. */
typedef enum net_enum_gain_mode {
	NET_THERMAL_FIXED = 1,
	NET_THERMAL_AUTO = 2
} net_enum_gain_mode_t;

#define NET_MAX_PALETTE_COLORS 256
#define NET_CUSTOM_PALETTE 0xFF

#endif
