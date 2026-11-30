#ifndef NET_APP_LIBS_UPGRADE_APP_SLOT_UPGRADE_H
#define NET_APP_LIBS_UPGRADE_APP_SLOT_UPGRADE_H

#include <stddef.h>

#define APP_SLOT_ROOT "/userdata/parkia"
#define APP_SLOT_DIR APP_SLOT_ROOT "/app"
#define APP_SLOT_BACKUP_DIR APP_SLOT_ROOT "/backup"
#define APP_SLOT_STAGING_DIR APP_SLOT_ROOT "/staging"

typedef struct {
	char version[64];
	char firmware_name[128];
} app_slot_upgrade_result_t;

/**
 * Apply a multi-component OTA package (gzip/plain tar .img).
 * Package must contain data.json with version, plus at least one of:
 *   main_app, net_app, fab_app, discovery_app, net_app_mcp,
 *   lib/libIRtekUVCSDK.so, www/
 * EMK is linked into net_app. lib/libemk.so in a package is ignored.
 * App and www components use merge-install semantics. Private libraries in the
 * package replace APP_SLOT_DIR/lib; a missing library is not an upgrade error.
 * net_app copies a missing library from APP_SLOT_BACKUP_DIR when it is loaded.
 *
 * @return 0 on success; -1 on failure (errbuf filled when provided)
 */
int app_slot_upgrade_apply(const char *filepath, app_slot_upgrade_result_t *out,
			   char *errbuf, size_t errbuf_len);

#endif
