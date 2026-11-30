#include "app_lib_bind.h"

#include "libs/file/file_util.h"
#include "libs/log/log.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>

#define SLOT_LIB "/userdata/parkia/app/lib"
#define BACKUP_LIB "/userdata/parkia/backup/lib"
#define FACTORY_LIB "/usr/lib/net_app"

static int same_file(const char *a, const char *b)
{
	struct stat sa;
	struct stat sb;

	if (stat(a, &sa) != 0 || stat(b, &sb) != 0)
		return 0;
	return sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
}

static int path_is_mounted(const char *path)
{
	FILE *fp;
	char line[512];
	int found = 0;

	fp = fopen("/proc/mounts", "r");
	if (!fp)
		return 0;
	while (fgets(line, sizeof(line), fp)) {
		char mnt[256];

		if (sscanf(line, "%*s %255s", mnt) != 1)
			continue;
		if (strcmp(mnt, path) == 0) {
			found = 1;
			break;
		}
	}
	fclose(fp);
	return found;
}

static int slot_has_file(void)
{
	DIR *dir;
	struct dirent *ent;
	int found = 0;

	dir = opendir(SLOT_LIB);
	if (!dir)
		return 0;
	while ((ent = readdir(dir)) != NULL) {
		if (strcmp(ent->d_name, ".") == 0 ||
		    strcmp(ent->d_name, "..") == 0)
			continue;
		found = 1;
		break;
	}
	closedir(dir);
	return found;
}

static int library_name_ok(const char *name)
{
	if (!name || !name[0] || strchr(name, '/') != NULL)
		return 0;
	return 1;
}

void app_lib_bind(void)
{
	struct stat st;

	/* Only bind after OTA has left something in the slot. An empty or
	 * missing directory must not hide factory /usr/lib/net_app. */
	if (stat(SLOT_LIB, &st) != 0 || !S_ISDIR(st.st_mode))
		return;
	if (!slot_has_file())
		return;
	if (same_file(SLOT_LIB, FACTORY_LIB) || path_is_mounted(FACTORY_LIB))
		return;
	if (mount(SLOT_LIB, FACTORY_LIB, NULL, MS_BIND, NULL) != 0) {
		LOGW("app lib bind %s -> %s failed: %s", SLOT_LIB, FACTORY_LIB,
		     strerror(errno));
		return;
	}
	LOGI("app lib bound %s -> %s", SLOT_LIB, FACTORY_LIB);
}

int app_lib_resolve(const char *name, char *path, size_t path_len)
{
	char active[320];
	char backup[320];

	if (!library_name_ok(name) || !path || path_len == 0)
		return -1;
	/* FACTORY_LIB is the bind mount of SLOT_LIB. The directory underneath
	 * the mount is not a second place to look. */
	snprintf(active, sizeof(active), "%s/%s", FACTORY_LIB, name);
	if (file_exists(active)) {
		snprintf(path, path_len, "%s", active);
		return 0;
	}
	snprintf(backup, sizeof(backup), "%s/%s", BACKUP_LIB, name);
	if (!file_exists(backup)) {
		LOGE("private lib %s missing from %s and %s", name, FACTORY_LIB,
		     BACKUP_LIB);
		return -1;
	}
	if (file_copy(backup, active) == 0) {
		file_chmod(active, 0755);
		LOGI("restored private lib %s from backup", name);
		snprintf(path, path_len, "%s", active);
		return 0;
	}
	LOGW("using backup copy of %s", name);
	snprintf(path, path_len, "%s", backup);
	return 0;
}
