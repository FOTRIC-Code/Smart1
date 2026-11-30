#ifndef NET_APP_LIBS_APP_LIB_BIND_H
#define NET_APP_LIBS_APP_LIB_BIND_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bind /userdata/parkia/app/lib over /usr/lib/net_app when the slot directory
 * contains any file. An empty or missing slot must not hide the factory libs. */
void app_lib_bind(void);

/* Path to dlopen for one private library. Does not open the library.
 * app_lib_bind() has already mounted /userdata/parkia/app/lib on
 * /usr/lib/net_app, so that directory is the only visible copy. Uses
 * /usr/lib/net_app/<name> when the file is there. Otherwise copies
 * /userdata/parkia/backup/lib/<name> into that directory and uses the copy.
 * If the copy cannot be written, the backup path itself is returned.
 * Returns -1 when neither place has the file. */
int app_lib_resolve(const char *name, char *path, size_t path_len);

#ifdef __cplusplus
}
#endif

#endif
