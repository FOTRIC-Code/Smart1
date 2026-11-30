#ifndef NET_APP_ALARM_TRANSFER_H
#define NET_APP_ALARM_TRANSFER_H

#include "net_common/net_common.h"

int alarm_transfer_init(void);
void alarm_transfer_uninit(void);
int alarm_ftp_upload(const alarm_event_t *event);
int alarm_ftp_upload_buffer(const alarm_event_t *event, const void *data,
			    size_t len);
int alarm_webhook_post(const alarm_event_t *event);
int alarm_webhook_post_removed(void);

#endif
