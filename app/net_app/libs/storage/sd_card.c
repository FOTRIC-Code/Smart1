#include "sd_card.h"

#include "libs/file/file_util.h"
#include "libs/log/log.h"
#include "libs/platform/command.h"
#include "libs/time/time_util.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#define SD_CARD_MIN_FREE_KB 16384
#define SD_CARD_MOUNT_DATA "utf8"
#define SD_CARD_TOOL_PATH "PATH=/sbin:/usr/sbin:/bin:/usr/bin"
#define SD_RECYCLE_SKIP_SEC 120

enum {
	SD_ST_READY = 0,
	SD_ST_NO_CARD = 1,
	SD_ST_UNFORMATTED = 2,
	SD_ST_ERROR = 3,
	SD_ST_READONLY = 4
};

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static int s_want_ro;
static int s_last_state = -1;

static int flag_write(const char *path)
{
	FILE *fp;

	fp = fopen(path, "w");
	if (!fp)
		return -1;
	fputs("1\n", fp);
	if (fclose(fp) != 0)
		return -1;
	return 0;
}

static const char *state_text(int state)
{
	switch (state) {
	case SD_ST_READY:
		return "ready";
	case SD_ST_NO_CARD:
		return "no card";
	case SD_ST_UNFORMATTED:
		return "unformatted";
	case SD_ST_READONLY:
		return "mounted read-only";
	default:
		return "error";
	}
}

static int sd_card_mount_opts(char *opts, size_t opts_sz)
{
	FILE *fp;
	char line[256];
	int found = 0;

	if (!opts || opts_sz == 0)
		return -1;
	opts[0] = '\0';
	fp = fopen("/proc/mounts", "r");
	if (!fp)
		return -1;
	while (fgets(line, sizeof(line), fp)) {
		char mnt[128];
		char o[128];

		if (sscanf(line, "%*s %127s %*s %127s", mnt, o) != 2)
			continue;
		if (strcmp(mnt, SD_CARD_MOUNT_DIR) == 0) {
			snprintf(opts, opts_sz, "%s", o);
			found = 1;
			break;
		}
	}
	fclose(fp);
	return found ? 0 : -1;
}

int sd_card_enough_space(void)
{
	struct statvfs st;
	uint64_t avail_kb;

	if (statvfs(SD_CARD_MOUNT_DIR, &st) != 0)
		return 0;
	avail_kb = ((uint64_t)st.f_bavail * (uint64_t)st.f_frsize) / 1024ULL;
	return avail_kb >= SD_CARD_MIN_FREE_KB;
}

static int is_yyyymmdd(const char *name)
{
	int i;

	if (!name || strlen(name) != 8)
		return 0;
	for (i = 0; i < 8; ++i) {
		if (name[i] < '0' || name[i] > '9')
			return 0;
	}
	return 1;
}

static int path_is_dir(const char *path)
{
	struct stat st;

	return path && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static int path_covers(const char *parent, const char *child)
{
	size_t n;

	if (!parent || !parent[0] || !child || !child[0])
		return 0;
	if (strcmp(parent, child) == 0)
		return 1;
	n = strlen(parent);
	return strncmp(child, parent, n) == 0 && child[n] == '/';
}

static int find_oldest_day(char *date, size_t date_sz)
{
	DIR *dir;
	struct dirent *ent;
	char oldest[16];

	if (!date || date_sz < 9)
		return -1;
	date[0] = '\0';
	oldest[0] = '\0';
	dir = opendir(SD_CARD_MOUNT_DIR);
	if (!dir)
		return -1;
	while ((ent = readdir(dir)) != NULL) {
		char path[192];

		if (!is_yyyymmdd(ent->d_name))
			continue;
		if (snprintf(path, sizeof(path), "%s/%s", SD_CARD_MOUNT_DIR,
			     ent->d_name) >= (int)sizeof(path))
			continue;
		if (!path_is_dir(path))
			continue;
		if (!oldest[0] || strcmp(ent->d_name, oldest) < 0)
			snprintf(oldest, sizeof(oldest), "%s", ent->d_name);
	}
	closedir(dir);
	if (!oldest[0])
		return 1;
	snprintf(date, date_sz, "%s", oldest);
	return 0;
}

static int parse_event_id(const char *name, int64_t *id)
{
	char *end = NULL;
	long long val;

	if (!name || !id || !name[0])
		return -1;
	errno = 0;
	val = strtoll(name, &end, 10);
	if (errno != 0 || !end || end == name || *end != '\0' || val <= 0)
		return -1;
	*id = (int64_t)val;
	return 0;
}

static int find_oldest_event(const char *day_dir, const char *keep_path,
			     char *out, size_t out_sz)
{
	DIR *day;
	struct dirent *type_ent;
	int64_t best_old = -1;
	int64_t best_any = -1;
	char path_old[256];
	char path_any[256];
	time_t now;

	if (!day_dir || !out || out_sz == 0)
		return -1;
	out[0] = '\0';
	path_old[0] = '\0';
	path_any[0] = '\0';
	now = time(NULL);
	day = opendir(day_dir);
	if (!day)
		return -1;
	while ((type_ent = readdir(day)) != NULL) {
		DIR *type_dir;
		struct dirent *id_ent;
		char type_path[256];

		if (type_ent->d_name[0] == '.')
			continue;
		if (snprintf(type_path, sizeof(type_path), "%s/%s", day_dir,
			     type_ent->d_name) >= (int)sizeof(type_path))
			continue;
		if (!path_is_dir(type_path))
			continue;
		type_dir = opendir(type_path);
		if (!type_dir)
			continue;
		while ((id_ent = readdir(type_dir)) != NULL) {
			char event_path[256];
			struct stat st;
			int64_t id;

			if (parse_event_id(id_ent->d_name, &id) != 0)
				continue;
			if (snprintf(event_path, sizeof(event_path), "%s/%s",
				     type_path, id_ent->d_name) >=
			    (int)sizeof(event_path))
				continue;
			if (stat(event_path, &st) != 0 || !S_ISDIR(st.st_mode))
				continue;
			if (path_covers(event_path, keep_path))
				continue;
			if (best_any < 0 || id < best_any) {
				best_any = id;
				snprintf(path_any, sizeof(path_any), "%s",
					 event_path);
			}
			if (now >= st.st_mtime &&
			    (now - st.st_mtime) < SD_RECYCLE_SKIP_SEC)
				continue;
			if (best_old < 0 || id < best_old) {
				best_old = id;
				snprintf(path_old, sizeof(path_old), "%s",
					 event_path);
			}
		}
		closedir(type_dir);
	}
	closedir(day);
	if (best_old >= 0)
		snprintf(out, out_sz, "%s", path_old);
	else if (best_any >= 0)
		snprintf(out, out_sz, "%s", path_any);
	else
		return 1;
	return 0;
}

static int sd_card_publish_ready(void)
{
	if (!sd_card_writable() || !sd_card_enough_space()) {
		unlink(SD_CARD_READY_FLAG);
		return -1;
	}
	if (flag_write(SD_CARD_READY_FLAG) != 0) {
		unlink(SD_CARD_READY_FLAG);
		return -1;
	}
	return 0;
}

static const char *sd_card_fs_dev(void)
{
	if (access(SD_CARD_DEV, F_OK) == 0)
		return SD_CARD_DEV;
	if (access(SD_CARD_DEV_WHOLE, F_OK) == 0)
		return SD_CARD_DEV_WHOLE;
	return NULL;
}

static int wait_dev(const char *path, int timeout_ms)
{
	int waited = 0;

	while (access(path, F_OK) != 0) {
		if (waited >= timeout_ms)
			return -1;
		usleep(100 * 1000);
		waited += 100;
	}
	return 0;
}

static int collect_dev_mounts(const char *want_dev, char mnts[][128], int max)
{
	FILE *fp;
	char line[256];
	int n = 0;

	if (!want_dev || !mnts || max <= 0)
		return 0;
	fp = fopen("/proc/mounts", "r");
	if (!fp)
		return 0;
	while (fgets(line, sizeof(line), fp) && n < max) {
		char dev[64];
		char mnt[128];
		int i;
		int dup = 0;

		if (sscanf(line, "%63s %127s", dev, mnt) != 2)
			continue;
		if (strcmp(dev, want_dev) != 0)
			continue;
		for (i = 0; i < n; ++i) {
			if (strcmp(mnts[i], mnt) == 0) {
				dup = 1;
				break;
			}
		}
		if (dup)
			continue;
		snprintf(mnts[n++], 128, "%s", mnt);
	}
	fclose(fp);
	return n;
}

static int device_is_mounted(const char *want_dev)
{
	char mnts[8][128];

	return collect_dev_mounts(want_dev, mnts, 8) > 0;
}

static void sort_mnts_deepest_first(char mnts[][128], int n)
{
	int i;
	int j;

	for (i = 0; i < n; ++i) {
		for (j = i + 1; j < n; ++j) {
			if (strlen(mnts[j]) > strlen(mnts[i])) {
				char tmp[128];

				snprintf(tmp, sizeof(tmp), "%s", mnts[i]);
				snprintf(mnts[i], 128, "%s", mnts[j]);
				snprintf(mnts[j], 128, "%s", tmp);
			}
		}
	}
}

/* Real umount only. A lazy detach leaves the block device busy for mkfs.
 * An open MP4 keeps this failing until EMK closes it. Longest record is 60s.
 */
static int unmount_strict(const char *want_dev)
{
	uint64_t deadline = time_mono_us() + 75ULL * 1000000ULL;
	int logged = 0;

	for (;;) {
		char mnts[8][128];
		int n = collect_dev_mounts(want_dev, mnts, 8);
		int i;

		if (n == 0 && !sd_card_mounted())
			return 0;
		sort_mnts_deepest_first(mnts, n);
		for (i = 0; i < n; ++i) {
			if (umount(mnts[i]) == 0)
				continue;
			if (!logged) {
				LOGW("sd_card umount %s: %s", mnts[i],
				     strerror(errno));
				logged = 1;
			}
		}
		if (sd_card_mounted() && umount(SD_CARD_MOUNT_DIR) != 0 &&
		    !logged) {
			LOGW("sd_card umount %s: %s", SD_CARD_MOUNT_DIR,
			     strerror(errno));
			logged = 1;
		}
		if (!device_is_mounted(want_dev) && !sd_card_mounted())
			return 0;
		if (time_mono_us() >= deadline)
			break;
		usleep(100 * 1000);
	}
	LOGW("sd_card %s still mounted", want_dev);
	return -1;
}

static int unmount_device(const char *want_dev)
{
	int round;
	int i;

	for (round = 0; round < 15; ++round) {
		char mnts[8][128];
		int n = collect_dev_mounts(want_dev, mnts, 8);

		if (n == 0)
			return 0;
		sort_mnts_deepest_first(mnts, n);
		for (i = 0; i < n; ++i) {
			if (umount(mnts[i]) == 0)
				continue;
			LOGW("sd_card umount %s: %s", mnts[i], strerror(errno));
			umount2(mnts[i], MNT_DETACH);
		}
		umount(want_dev);
		usleep(100 * 1000);
	}
	if (!device_is_mounted(want_dev))
		return 0;
	LOGW("sd_card %s still mounted", want_dev);
	return -1;
}

static int unmount_unlocked(void)
{
	int rc;

	unlink(SD_CARD_READY_FLAG);
	sync();
	rc = unmount_device(SD_CARD_DEV);
	if (sd_card_mounted()) {
		if (umount(SD_CARD_MOUNT_DIR) != 0)
			umount2(SD_CARD_MOUNT_DIR, MNT_DETACH);
	}
	return rc;
}

static int do_mount(int read_only)
{
	unsigned long flags = MS_NOATIME;

	if (read_only)
		flags |= MS_RDONLY;
	file_mkdir_p(SD_CARD_MOUNT_DIR);

	if (sd_card_mounted()) {
		if (read_only) {
			unlink(SD_CARD_READY_FLAG);
			sync();
		}
		if (sd_card_mounted_ro() != !!read_only) {
			flags |= MS_REMOUNT;
			if (mount(NULL, SD_CARD_MOUNT_DIR, NULL, flags,
				  SD_CARD_MOUNT_DATA) != 0) {
				LOGW("sd_card remount %s failed: %s",
				     read_only ? "ro" : "rw", strerror(errno));
				return -1;
			}
		}
	} else {
		const char *dev = sd_card_fs_dev();

		if (!dev)
			return -1;
		if (mount(dev, SD_CARD_MOUNT_DIR, "vfat", flags,
			  SD_CARD_MOUNT_DATA) != 0) {
			LOGW("sd_card mount %s %s failed: %s", dev,
			     read_only ? "ro" : "rw", strerror(errno));
			return -1;
		}
	}

	if (read_only) {
		unlink(SD_CARD_READY_FLAG);
		return 0;
	}
	if (sd_card_mounted_ro() || sd_card_publish_ready() != 0)
		return -1;
	return 0;
}

static int refresh_unlocked(void)
{
	int state;

	file_mkdir_p(SD_CARD_MOUNT_DIR);
	if (!sd_card_fs_dev()) {
		unmount_unlocked();
		state = SD_ST_NO_CARD;
	} else if (do_mount(s_want_ro) != 0) {
		unlink(SD_CARD_READY_FLAG);
		state = sd_card_mounted() ? SD_ST_ERROR : SD_ST_UNFORMATTED;
	} else if (s_want_ro) {
		state = SD_ST_READONLY;
	} else {
		state = SD_ST_READY;
	}

	if (state != s_last_state) {
		LOGI("sd_card %s (%s)", state_text(state),
		     s_want_ro ? "want ro" : "want rw");
		s_last_state = state;
	}
	return state;
}

int sd_card_present(void)
{
	return access(SD_CARD_DEV, F_OK) == 0 ||
	       access(SD_CARD_DEV_WHOLE, F_OK) == 0;
}

int sd_card_mounted(void)
{
	char opts[128];

	return sd_card_mount_opts(opts, sizeof(opts)) == 0;
}

int sd_card_mounted_ro(void)
{
	char opts[128];
	char padded[136];

	if (sd_card_mount_opts(opts, sizeof(opts)) != 0)
		return 0;
	if (snprintf(padded, sizeof(padded), ",%s,", opts) >=
	    (int)sizeof(padded))
		return 0;
	return strstr(padded, ",ro,") != NULL;
}

int sd_card_writable(void)
{
	char path[192];
	FILE *fp;
	int ok = 0;

	if (snprintf(path, sizeof(path), "%s/.rw_probe", SD_CARD_MOUNT_DIR) >=
	    (int)sizeof(path))
		return 0;
	fp = fopen(path, "w");
	if (!fp)
		return 0;
	if (fputc('1', fp) != EOF && fflush(fp) == 0)
		ok = 1;
	if (fclose(fp) != 0)
		ok = 0;
	unlink(path);
	return ok;
}

int sd_card_init(int read_only)
{
	pthread_mutex_lock(&s_lock);
	s_want_ro = !!read_only;
	refresh_unlocked();
	pthread_mutex_unlock(&s_lock);
	return 0;
}

void sd_card_uninit(void)
{
	pthread_mutex_lock(&s_lock);
	unmount_unlocked();
	s_last_state = -1;
	pthread_mutex_unlock(&s_lock);
}

int sd_card_mount_ro(void)
{
	int rc;

	pthread_mutex_lock(&s_lock);
	s_want_ro = 1;
	rc = do_mount(1);
	pthread_mutex_unlock(&s_lock);
	return rc;
}

int sd_card_mount_rw(void)
{
	int rc;

	pthread_mutex_lock(&s_lock);
	s_want_ro = 0;
	rc = do_mount(0);
	pthread_mutex_unlock(&s_lock);
	return rc;
}

static int mkfs_vfat(const char *dev, int whole_disk)
{
	char cmd[320];
	char out[512];
	int st;

	if (snprintf(cmd, sizeof(cmd),
		     SD_CARD_TOOL_PATH
		     " mkfs.vfat -F 32 -n PARKIA %s%s 2>&1 || "
		     SD_CARD_TOOL_PATH
		     " mkfs.fat -F 32 -n PARKIA %s%s 2>&1",
		     whole_disk ? "-I " : "", dev,
		     whole_disk ? "-I " : "", dev) >= (int)sizeof(cmd))
		return -1;
	out[0] = '\0';
	st = net_read_command_output(cmd, out, sizeof(out));
	if (st == 0)
		return 0;
	LOGE("sd_card mkfs %s failed st=%d: %s", dev, st, out);
	return -1;
}

int sd_card_format(void)
{
	const char *dev;
	int rc;
	int whole = 0;

	pthread_mutex_lock(&s_lock);
	unlink(SD_CARD_READY_FLAG);
	sync();
	if (unmount_strict(SD_CARD_DEV) != 0) {
		LOGE("sd_card format aborted: %s still busy", SD_CARD_DEV);
		sd_card_format_error_set(1);
		refresh_unlocked();
		pthread_mutex_unlock(&s_lock);
		return -1;
	}

	if (access(SD_CARD_DEV, F_OK) == 0) {
		dev = SD_CARD_DEV;
	} else if (access(SD_CARD_DEV_WHOLE, F_OK) == 0 &&
		   access("/dev/mmcblk0p2", F_OK) != 0) {
		rc = net_run_command(SD_CARD_TOOL_PATH
				     " parted -s " SD_CARD_DEV_WHOLE
				     " -- mklabel msdos mkpart primary fat32 "
				     "1MiB 100%");
		if (rc != 0)
			LOGW("sd_card parted rc=%d", rc);
		net_run_command(SD_CARD_TOOL_PATH " partprobe "
				SD_CARD_DEV_WHOLE " >/dev/null 2>&1");
		wait_dev(SD_CARD_DEV, 3000);
		if (access(SD_CARD_DEV, F_OK) == 0)
			dev = SD_CARD_DEV;
		else {
			dev = SD_CARD_DEV_WHOLE;
			whole = 1;
		}
	} else {
		LOGE("sd_card format: no filesystem device");
		sd_card_format_error_set(1);
		refresh_unlocked();
		pthread_mutex_unlock(&s_lock);
		return -1;
	}

	rc = mkfs_vfat(dev, whole);
	if (rc != 0) {
		sd_card_format_error_set(1);
		refresh_unlocked();
		pthread_mutex_unlock(&s_lock);
		return -1;
	}
	sd_card_format_error_set(0);
	if (do_mount(s_want_ro) != 0)
		LOGW("sd_card remount after format failed");
	pthread_mutex_unlock(&s_lock);
	return 0;
}

int sd_card_capacity_mb(int *cap_mb)
{
	FILE *fp;
	unsigned long long sectors = 0;

	if (!cap_mb)
		return -1;
	fp = fopen("/sys/block/mmcblk0/size", "r");
	if (!fp)
		return -1;
	if (fscanf(fp, "%llu", &sectors) != 1) {
		fclose(fp);
		return -1;
	}
	fclose(fp);
	*cap_mb = (int)(sectors / 2048ULL);
	return 0;
}

int sd_card_space_mb(int *cap_mb, int *free_mb)
{
	struct statvfs st;
	uint64_t cap;
	uint64_t avail;

	if (!cap_mb || !free_mb)
		return -1;
	if (statvfs(SD_CARD_MOUNT_DIR, &st) != 0)
		return -1;
	cap = ((uint64_t)st.f_blocks * (uint64_t)st.f_frsize) /
	      (1024ULL * 1024ULL);
	avail = ((uint64_t)st.f_bavail * (uint64_t)st.f_frsize) /
		(1024ULL * 1024ULL);
	*cap_mb = (int)cap;
	*free_mb = (int)avail;
	return 0;
}

int sd_card_recycle_oldest(const char *keep_path, char *deleted_path,
			   size_t path_sz)
{
	char oldest[16];
	char today[16];
	char day_path[192];
	char event_path[256];
	int found;
	int rc;
	int keep_in_oldest;

	if (!deleted_path || path_sz == 0)
		return -1;
	deleted_path[0] = '\0';

	pthread_mutex_lock(&s_lock);
	if (!sd_card_mounted() || sd_card_mounted_ro()) {
		pthread_mutex_unlock(&s_lock);
		return -1;
	}
	found = find_oldest_day(oldest, sizeof(oldest));
	if (found != 0) {
		pthread_mutex_unlock(&s_lock);
		return found;
	}
	if (snprintf(day_path, sizeof(day_path), "%s/%s", SD_CARD_MOUNT_DIR,
		     oldest) >= (int)sizeof(day_path)) {
		pthread_mutex_unlock(&s_lock);
		return -1;
	}
	if (time_format_local_us(time_now_us(), "%Y%m%d", today,
				 sizeof(today)) < 0)
		today[0] = '\0';
	keep_in_oldest = path_covers(day_path, keep_path);

	if (today[0] && strcmp(oldest, today) != 0 && !keep_in_oldest) {
		rc = file_remove_tree(day_path);
		if (rc == 0 &&
		    snprintf(deleted_path, path_sz, "%s", day_path) >=
			    (int)path_sz)
			deleted_path[0] = '\0';
		pthread_mutex_unlock(&s_lock);
		if (rc != 0) {
			LOGW("sd_card recycle day %s failed", oldest);
			return -1;
		}
		LOGI("sd_card recycle day %s", oldest);
		return 0;
	}

	found = find_oldest_event(day_path, keep_path, event_path,
				  sizeof(event_path));
	if (found < 0) {
		pthread_mutex_unlock(&s_lock);
		return -1;
	}
	if (found > 0) {
		if (path_covers(day_path, keep_path)) {
			pthread_mutex_unlock(&s_lock);
			return 1;
		}
		rc = file_remove_tree(day_path);
		if (rc != 0) {
			pthread_mutex_unlock(&s_lock);
			return 1;
		}
		if (snprintf(deleted_path, path_sz, "%s", day_path) >=
		    (int)path_sz)
			deleted_path[0] = '\0';
		pthread_mutex_unlock(&s_lock);
		return 0;
	}
	rc = file_remove_tree(event_path);
	if (rc == 0 &&
	    snprintf(deleted_path, path_sz, "%s", event_path) >= (int)path_sz)
		deleted_path[0] = '\0';
	pthread_mutex_unlock(&s_lock);
	if (rc != 0) {
		LOGW("sd_card recycle event %s failed", event_path);
		return -1;
	}
	LOGI("sd_card recycle event %s", event_path);
	return 0;
}

int sd_card_refresh_ready(void)
{
	int rc;

	pthread_mutex_lock(&s_lock);
	rc = sd_card_publish_ready();
	pthread_mutex_unlock(&s_lock);
	return rc;
}

int sd_card_format_error_set(int on)
{
	if (!on) {
		unlink(SD_CARD_FORMAT_ERROR);
		return 0;
	}
	return flag_write(SD_CARD_FORMAT_ERROR);
}

int sd_card_format_error_present(void)
{
	return access(SD_CARD_FORMAT_ERROR, F_OK) == 0;
}
