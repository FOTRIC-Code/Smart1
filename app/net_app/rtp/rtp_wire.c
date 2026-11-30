#include "rtp_wire.h"

#include "libs/binary/binary_writer.h"
#include "libs/unit/unit_convert.h"
#include "net_common/net_enums.h"

static int alarm_id_u32(const alarm_event_t *event, uint32_t *alarm_id)
{
	if (!event || !alarm_id || event->id < 0 ||
	    (uint64_t)event->id > UINT32_MAX)
		return -1;
	*alarm_id = (uint32_t)event->id;
	return 0;
}

/* net_alarm_device_info: ip[64], port_no, channel_id */
static int write_dev_info(bin_writer_t *out)
{
	if (bin_writer_text(out, RTP_WIRE_DEV_INFO_IP_SIZE, g_dev_info.ip,
			   sizeof(g_dev_info.ip)) != 0)
		return -1;
	if (bin_writer_le16(out, g_dev_info.port_no) != 0)
		return -1;
	return bin_writer_le32(out, g_dev_info.channel_id);
}

/* net_alarmer: serial_no[64], device_name[128], link_port, device_ip[128] */
static int write_alarmer(bin_writer_t *out)
{
	if (bin_writer_text(out, RTP_WIRE_ALARMER_SERIAL_SIZE,
			   g_config.hsi_info.serial_no,
			   sizeof(g_config.hsi_info.serial_no)) != 0)
		return -1;
	if (bin_writer_text(out, RTP_WIRE_ALARMER_NAME_SIZE,
			   g_config.hsi_info.name,
			   sizeof(g_config.hsi_info.name)) != 0)
		return -1;
	if (bin_writer_le16(out, g_dev_info.port_no) != 0)
		return -1;
	return bin_writer_text(out, RTP_WIRE_ALARMER_IP_SIZE, g_dev_info.ip,
			       sizeof(g_dev_info.ip));
}

static int write_type_values(bin_writer_t *out, const alarm_event_t *event)
{
	switch (event->type) {
	case NET_ALARM_INTRUSION:
		return bin_writer_le32(out, (uint32_t)event->motion_level);
	case NET_ALARM_HIGH_TEMP:
		if (bin_writer_f32(out, unit_round1f(event->temperature)) != 0)
			return -1;
		return bin_writer_f32(out, unit_round1f(event->threshold));
	case NET_ALARM_TEMP_DETECT:
		if (bin_writer_f32(out, unit_round1f(event->temperature)) != 0)
			return -1;
		if (bin_writer_f32(out, unit_round1f(event->baseline)) != 0)
			return -1;
		return bin_writer_f32(out, event->slope);
	default:
		return -1;
	}
}

/*
 * Type-specific alarm_info:
 *   timestamp_us, dev_info, values, message_length, message
 */
static int write_alarm_info(bin_writer_t *out, const alarm_event_t *event)
{
	size_t message_size = bin_text_len(event->message, ALARM_EVENT_MESSAGE_MAX);

	if (bin_writer_le64(out, event->timestamp_us) != 0)
		return -1;
	if (write_dev_info(out) != 0)
		return -1;
	if (write_type_values(out, event) != 0)
		return -1;
	if (bin_writer_le32(out, (uint32_t)message_size) != 0)
		return -1;
	return bin_writer_bytes(out, event->message, message_size);
}

/* net_alarm_info: type, alarmer, alarm_info_length, alarm_info, alarm_id */
static int write_alarm_body(bin_writer_t *out, const alarm_event_t *event)
{
	size_t length_at;
	size_t info_at;
	size_t info_size;
	uint32_t alarm_id;

	if (alarm_id_u32(event, &alarm_id) != 0)
		return -1;
	if (bin_writer_le32(out, (uint32_t)event->type) != 0)
		return -1;
	if (write_alarmer(out) != 0)
		return -1;

	length_at = out->used;
	if (bin_writer_le32(out, 0) != 0)
		return -1;
	info_at = out->used;
	if (write_alarm_info(out, event) != 0)
		return -1;
	info_size = out->used - info_at;
	if (info_size > UINT32_MAX ||
	    bin_writer_patch_le32(out, length_at, (uint32_t)info_size) != 0)
		return -1;
	return bin_writer_le32(out, alarm_id);
}

static int measure_alarm_body(const alarm_event_t *event, size_t *size)
{
	bin_writer_t out;

	bin_writer_init_count(&out);
	if (write_alarm_body(&out, event) != 0)
		return -1;
	*size = out.used;
	return 0;
}

int rtp_wire_encode_tcp_header(const rtp_wire_tcp_header_t *header,
			       uint8_t out[RTP_WIRE_TCP_HEADER_SIZE])
{
	bin_writer_t wire;

	if (!header || !out)
		return -1;
	bin_writer_init(&wire, out, RTP_WIRE_TCP_HEADER_SIZE);
	if (bin_writer_u8(&wire, RTP_WIRE_MARKER) != 0 ||
	    bin_writer_skip(&wire, 3) != 0 ||
	    bin_writer_be32(&wire, header->payload_size) != 0)
		return -1;
	return 0;
}

int rtp_wire_encode_rtp_header(const rtp_wire_rtp_header_t *header,
			       uint8_t out[RTP_WIRE_RTP_HEADER_SIZE])
{
	bin_writer_t wire;
	uint8_t flags;

	if (!header || !out || header->payload_type > 0x7fU)
		return -1;
	flags = (uint8_t)((header->marker ? 0x80U : 0U) | header->payload_type);
	bin_writer_init(&wire, out, RTP_WIRE_RTP_HEADER_SIZE);
	if (bin_writer_u8(&wire, (uint8_t)(RTP_WIRE_RTP_VERSION << 6)) != 0 ||
	    bin_writer_u8(&wire, flags) != 0 ||
	    bin_writer_be16(&wire, header->sequence) != 0 ||
	    bin_writer_be32(&wire, header->timestamp_ms) != 0)
		return -1;
	return 0;
}

int rtp_wire_encode_frame_header(const rtp_wire_frame_header_t *header,
				 uint8_t out[RTP_WIRE_FRAME_HEADER_SIZE])
{
	bin_writer_t wire;

	if (!header || !out)
		return -1;
	bin_writer_init(&wire, out, RTP_WIRE_FRAME_HEADER_SIZE);
	if (bin_writer_le16(&wire, header->message_type) != 0 ||
	    bin_writer_le16(&wire, header->flags) != 0 ||
	    bin_writer_le32(&wire, header->body_size) != 0 ||
	    bin_writer_le64(&wire, header->timestamp_us) != 0)
		return -1;
	return 0;
}

int rtp_wire_encode_alarm_body(const alarm_event_t *event, uint8_t *out,
			       size_t capacity, size_t *written)
{
	bin_writer_t wire;

	if (!event || !out || !written)
		return -1;
	bin_writer_init(&wire, out, capacity);
	if (write_alarm_body(&wire, event) != 0)
		return -1;
	*written = wire.used;
	return 0;
}

int rtp_wire_encode_alarm_frame(const alarm_event_t *event, uint16_t sequence,
				uint8_t *out, size_t capacity,
				size_t *written)
{
	rtp_wire_tcp_header_t tcp_header;
	rtp_wire_rtp_header_t rtp_header;
	rtp_wire_frame_header_t frame_header;
	size_t body_size;
	size_t encoded_body_size;
	size_t offset = 0;

	if (!event || !out || !written ||
	    measure_alarm_body(event, &body_size) != 0 ||
	    body_size > UINT32_MAX ||
	    capacity < RTP_WIRE_TCP_HEADER_SIZE + RTP_WIRE_RTP_HEADER_SIZE +
			       RTP_WIRE_FRAME_HEADER_SIZE + body_size)
		return -1;

	tcp_header.payload_size = (uint32_t)(RTP_WIRE_RTP_HEADER_SIZE +
					    RTP_WIRE_FRAME_HEADER_SIZE +
					    body_size);
	rtp_header.sequence = sequence;
	rtp_header.timestamp_ms = (uint32_t)(event->timestamp_us / 1000ULL);
	rtp_header.marker = 1;
	rtp_header.payload_type = RTP_WIRE_RTP_PAYLOAD_TYPE;
	frame_header.message_type = RTP_WIRE_MESSAGE_ALARM;
	frame_header.flags = 0;
	frame_header.body_size = (uint32_t)body_size;
	frame_header.timestamp_us = event->timestamp_us;

	if (rtp_wire_encode_tcp_header(&tcp_header, out + offset) != 0)
		return -1;
	offset += RTP_WIRE_TCP_HEADER_SIZE;
	if (rtp_wire_encode_rtp_header(&rtp_header, out + offset) != 0)
		return -1;
	offset += RTP_WIRE_RTP_HEADER_SIZE;
	if (rtp_wire_encode_frame_header(&frame_header, out + offset) != 0)
		return -1;
	offset += RTP_WIRE_FRAME_HEADER_SIZE;
	if (rtp_wire_encode_alarm_body(event, out + offset, capacity - offset,
				       &encoded_body_size) != 0 ||
	    encoded_body_size != body_size)
		return -1;

	*written = offset + encoded_body_size;
	return 0;
}
