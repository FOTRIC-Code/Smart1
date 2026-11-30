#ifndef NET_APP_ALARM_STORE_H
#define NET_APP_ALARM_STORE_H

#include "net_common/net_common.h"

int alarm_store_init(void);
int alarm_store_insert(alarm_event_t *event);
/* Free space for a new alarm file. keep_path is the event dir being written. */
void alarm_store_recycle_if_needed(const char *keep_path);
/* Delete one oldest day/event. 0 if something was removed. */
int alarm_store_recycle_oldest(const char *keep_path);

#endif
