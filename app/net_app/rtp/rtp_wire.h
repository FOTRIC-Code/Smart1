#ifndef NET_APP_RTP_WIRE_H
#define NET_APP_RTP_WIRE_H

#include "net_common/net_common.h"

#include <stddef.h>
#include <stdint.h>

#define RTP_WIRE_TCP_HEADER_SIZE 8U
#define RTP_WIRE_RTP_HEADER_SIZE 8U
#define RTP_WIRE_FRAME_HEADER_SIZE 16U
#define RTP_WIRE_TYPE_SIZE 4U
#define RTP_WIRE_ALARM_INFO_LENGTH_SIZE 4U
#define RTP_WIRE_ALARM_ID_SIZE 4U
#define RTP_WIRE_TIMESTAMP_SIZE 8U
#define RTP_WIRE_MESSAGE_LENGTH_SIZE 4U

#define RTP_WIRE_MARKER 0x24U
#define RTP_WIRE_RTP_VERSION 2U
#define RTP_WIRE_RTP_PAYLOAD_TYPE 96U

/*
 * Alarm body matches SDK net_alarm_info. Little-endian, 1-byte alignment:
 *   LE32 type
 *   net_alarmer (322): serial_no[64], device_name[128],
 *     LE16 link_port, device_ip[128]
 *   LE32 alarm_info_length
 *   alarm_info
 *   LE32 alarm_id
 * alarm_info_length counts only the alarm_info bytes.
 * alarm_info:
 *   LE64 timestamp_us
 *   dev_info (70): ip[64], LE16 port_no, LE32 channel_id
 *   intrusion: LE32 motion_level
 *   high_temp: float32 temperature, float32 threshold
 *   temp_detect: float32 temperature, float32 baseline, float32 slope
 *   LE32 message_length + message bytes, no trailing NUL
 * video_path is not sent. JSON omits both length fields.
 */
#define RTP_WIRE_ALARMER_SERIAL_SIZE 64U
#define RTP_WIRE_ALARMER_NAME_SIZE 128U
#define RTP_WIRE_ALARMER_IP_SIZE 128U
#define RTP_WIRE_ALARMER_SIZE \
	(RTP_WIRE_ALARMER_SERIAL_SIZE + RTP_WIRE_ALARMER_NAME_SIZE + 2U + \
	 RTP_WIRE_ALARMER_IP_SIZE)
#if RTP_WIRE_ALARMER_SIZE != 322U
#error "RTP alarmer size must match SDK net_alarmer (322)"
#endif
#define RTP_WIRE_DEV_INFO_IP_SIZE 64U
#define RTP_WIRE_DEV_INFO_SIZE (RTP_WIRE_DEV_INFO_IP_SIZE + 2U + 4U)
#if RTP_WIRE_DEV_INFO_SIZE != 70U
#error "RTP dev_info size must be 70 (1-byte alignment)"
#endif
#define RTP_WIRE_MAX_ALARM_NUMERIC_SIZE 12U
#define RTP_WIRE_MAX_ALARM_INFO_SIZE \
	(RTP_WIRE_TIMESTAMP_SIZE + RTP_WIRE_DEV_INFO_SIZE + \
	 RTP_WIRE_MAX_ALARM_NUMERIC_SIZE + RTP_WIRE_MESSAGE_LENGTH_SIZE + \
	 ALARM_EVENT_MESSAGE_MAX)
#define RTP_WIRE_MAX_ALARM_BODY_SIZE \
	(RTP_WIRE_TYPE_SIZE + RTP_WIRE_ALARMER_SIZE + \
	 RTP_WIRE_ALARM_INFO_LENGTH_SIZE + RTP_WIRE_MAX_ALARM_INFO_SIZE + \
	 RTP_WIRE_ALARM_ID_SIZE)
#define RTP_WIRE_MAX_ALARM_FRAME_SIZE \
	(RTP_WIRE_TCP_HEADER_SIZE + RTP_WIRE_RTP_HEADER_SIZE + \
	 RTP_WIRE_FRAME_HEADER_SIZE + RTP_WIRE_MAX_ALARM_BODY_SIZE)

typedef enum rtp_wire_message_type {
	RTP_WIRE_MESSAGE_THERMAL_STREAM = 1,
	RTP_WIRE_MESSAGE_ALARM = 2,
} rtp_wire_message_type_t;

/*
 * These are host-order descriptions of each wire header. Encoding functions
 * below perform the required little-/big-endian conversion explicitly.
 */
typedef struct rtp_wire_tcp_header {
	uint32_t payload_size;
} rtp_wire_tcp_header_t;

typedef struct rtp_wire_rtp_header {
	uint16_t sequence;
	uint32_t timestamp_ms;
	uint8_t marker;
	uint8_t payload_type;
} rtp_wire_rtp_header_t;

typedef struct rtp_wire_frame_header {
	uint16_t message_type;
	uint16_t flags;
	uint32_t body_size;
	uint64_t timestamp_us;
} rtp_wire_frame_header_t;

int rtp_wire_encode_tcp_header(const rtp_wire_tcp_header_t *header,
			       uint8_t out[RTP_WIRE_TCP_HEADER_SIZE]);
int rtp_wire_encode_rtp_header(const rtp_wire_rtp_header_t *header,
			       uint8_t out[RTP_WIRE_RTP_HEADER_SIZE]);
int rtp_wire_encode_frame_header(const rtp_wire_frame_header_t *header,
				 uint8_t out[RTP_WIRE_FRAME_HEADER_SIZE]);
int rtp_wire_encode_alarm_body(const alarm_event_t *event, uint8_t *out,
			       size_t capacity, size_t *written);
int rtp_wire_encode_alarm_frame(const alarm_event_t *event, uint16_t sequence,
				uint8_t *out, size_t capacity,
				size_t *written);

#endif
