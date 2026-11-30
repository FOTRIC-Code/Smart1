#ifndef NET_APP_ALARM_WORKER_H
#define NET_APP_ALARM_WORKER_H

#include "net_common/net_common.h"

int alarm_worker_start(void);
void alarm_worker_stop(void);
int alarm_worker_submit(const alarm_event_t *event);

#endif
