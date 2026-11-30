#ifndef NET_APP_LIBS_STORAGE_SD_CARD_H
#define NET_APP_LIBS_STORAGE_SD_CARD_H

#include <stddef.h>

#define SD_CARD_DEV "/dev/mmcblk0p1"
#define SD_CARD_DEV_WHOLE "/dev/mmcblk0"
#define SD_CARD_MOUNT_DIR "/userdata/parkia/record"
#define SD_CARD_READY_FLAG SD_CARD_MOUNT_DIR "/.record_ready"
#define SD_CARD_FORMAT_ERROR "/var/run/sdcard.format.error"
#define SD_CARD_NAME_MAX 64
#define SD_CARD_VOLUME_ID 0

/* Writable volume fields. capacity / free / status are live. */
typedef struct storage_volume {
	int id;
	char name[SD_CARD_NAME_MAX];
	int attr; /* 0=rw, 1=readonly */
	int recycling;
} storage_volume_t;

int sd_card_present(void);
int sd_card_mounted(void);
int sd_card_mounted_ro(void);
int sd_card_writable(void);

int sd_card_init(int read_only);
void sd_card_uninit(void);

int sd_card_mount_ro(void);
int sd_card_mount_rw(void);

/* VFAT format of SD_CARD_DEV. 0 on success. */
int sd_card_format(void);

int sd_card_capacity_mb(int *cap_mb);
int sd_card_space_mb(int *cap_mb, int *free_mb);
/* 1 if free space is at least 16MB. */
int sd_card_enough_space(void);

/*
 * Delete the oldest YYYYMMDD day under the mount so recording can continue.
 * If that day is today, delete its oldest event directory instead.
 * keep_path is not deleted (the event currently being written).
 * 0: deleted (path written), 1: nothing left, -1: error.
 */
int sd_card_recycle_oldest(const char *keep_path, char *deleted_path,
			   size_t path_sz);
int sd_card_refresh_ready(void);

int sd_card_format_error_set(int on);
int sd_card_format_error_present(void);

#endif
