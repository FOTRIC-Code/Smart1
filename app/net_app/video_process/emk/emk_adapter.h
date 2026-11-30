#ifndef NET_APP_EMK_ADAPTER_H
#define NET_APP_EMK_ADAPTER_H

#include <stddef.h>
#include <stdint.h>

int emk_adapter_start(void);
void emk_adapter_stop(void);

/* Non-blocking: keeps only the latest encoded access unit. */
void emk_adapter_push_h264(const void *data, size_t len, uint64_t pts_ms);
int emk_adapter_take_idr_request(void);

int emk_adapter_record(const char *path, unsigned int back_ms,
		       unsigned int forward_ms);

int emk_adapter_webrtc_answer(const char *offer, const char *stream,
			      const char *candidate_ip, char **out_answer,
			      char *errbuf, size_t errbuf_sz);

#endif
