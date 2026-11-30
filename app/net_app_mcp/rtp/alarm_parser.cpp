#include "rtp/alarm_parser.h"

#include <cstring>

namespace
{
const uint8_t kTcpMarker = 0x24;
const uint32_t kRtpHeaderSize = 8;
const uint32_t kFrameHeaderSize = 16;
const uint32_t kAlarmMessageType = 2;
const uint32_t kAlarmerSize = 322;
const uint32_t kDeviceInfoSize = 70;
const uint32_t kMaxPayloadSize = 4096;
const uint32_t kMaxMessageSize = 96;

uint16_t read_le16(const uint8_t *data)
{
	return static_cast<uint16_t>(data[0]) |
	       static_cast<uint16_t>(data[1] << 8);
}

uint32_t read_le32(const uint8_t *data)
{
	return static_cast<uint32_t>(data[0]) |
	       (static_cast<uint32_t>(data[1]) << 8) |
	       (static_cast<uint32_t>(data[2]) << 16) |
	       (static_cast<uint32_t>(data[3]) << 24);
}

uint64_t read_le64(const uint8_t *data)
{
	uint64_t value = 0;

	for (int i = 7; i >= 0; --i)
		value = (value << 8) | data[i];
	return value;
}

uint32_t read_be32(const uint8_t *data)
{
	return (static_cast<uint32_t>(data[0]) << 24) |
	       (static_cast<uint32_t>(data[1]) << 16) |
	       (static_cast<uint32_t>(data[2]) << 8) |
	       static_cast<uint32_t>(data[3]);
}

float read_float(const uint8_t *data)
{
	uint32_t bits = read_le32(data);
	float value;

	std::memcpy(&value, &bits, sizeof(value));
	return value;
}

std::string fixed_text(const uint8_t *data, size_t size)
{
	size_t length = 0;

	while (length < size && data[length] != 0)
		++length;
	return std::string(reinterpret_cast<const char *>(data), length);
}

bool take(const uint8_t **cursor, size_t *remaining, size_t size,
	  const uint8_t **value)
{
	if (!cursor || !remaining || !value || *remaining < size)
		return false;
	*value = *cursor;
	*cursor += size;
	*remaining -= size;
	return true;
}

bool parse_event(const uint8_t *payload, size_t size, AlarmEvent *event,
		 std::string *error)
{
	const uint8_t *cursor;
	size_t remaining;
	const uint8_t *value;
	const uint8_t *info = nullptr;
	const uint8_t *alarm_id_data = nullptr;
	const uint8_t *info_cursor = nullptr;
	size_t info_remaining = 0;
	uint32_t info_length;
	uint32_t message_length;

	if (size < kRtpHeaderSize + kFrameHeaderSize || !event)
		return false;
	if ((payload[0] >> 6) != 2 ||
	    read_le32(payload + 12) != size - kRtpHeaderSize - kFrameHeaderSize ||
	    read_le16(payload + 8) != kAlarmMessageType) {
		if (error)
			*error = "invalid RTP or alarm frame header";
		return false;
	}
	cursor = payload + kRtpHeaderSize + kFrameHeaderSize;
	remaining = size - kRtpHeaderSize - kFrameHeaderSize;
	if (!take(&cursor, &remaining, 4, &value))
		return false;
	event->type = read_le32(value);
	if (event->type < 2 || event->type > 4)
		return true;
	if (!take(&cursor, &remaining, kAlarmerSize, &value))
		goto invalid;
	event->serial_no = fixed_text(value, 64);
	event->device_name = fixed_text(value + 64, 128);
	event->link_port = read_le16(value + 192);
	event->device_ip = fixed_text(value + 194, 128);
	if (!take(&cursor, &remaining, 4, &value))
		goto invalid;
	info_length = read_le32(value);
	if (info_length > remaining || remaining - info_length < 4)
		goto invalid;
	info = cursor;
	if (!take(&cursor, &remaining, info_length, &value))
		goto invalid;
	if (!take(&cursor, &remaining, 4, &alarm_id_data) || remaining != 0)
		goto invalid;
	event->alarm_id = read_le32(alarm_id_data);

	info_cursor = info;
	info_remaining = info_length;
	if (!take(&info_cursor, &info_remaining, 8, &value))
		goto invalid;
	event->timestamp_us = read_le64(value);
	if (!take(&info_cursor, &info_remaining, kDeviceInfoSize, &value))
		goto invalid;
	event->source_ip = fixed_text(value, 64);
	event->source_port = read_le16(value + 64);
	event->channel_id = read_le32(value + 66);

	if (event->type == 2) {
		if (!take(&info_cursor, &info_remaining, 4, &value))
			goto invalid;
		event->motion_level = read_le32(value);
	} else if (event->type == 3) {
		if (!take(&info_cursor, &info_remaining, 8, &value))
			goto invalid;
		event->temperature = read_float(value);
		event->threshold = read_float(value + 4);
	} else {
		if (!take(&info_cursor, &info_remaining, 12, &value))
			goto invalid;
		event->temperature = read_float(value);
		event->baseline = read_float(value + 4);
		event->slope = read_float(value + 8);
	}
	if (!take(&info_cursor, &info_remaining, 4, &value))
		goto invalid;
	message_length = read_le32(value);
	if (message_length > kMaxMessageSize || message_length != info_remaining)
		goto invalid;
	event->message.assign(reinterpret_cast<const char *>(info_cursor),
			      message_length);
	(void)remaining;
	return true;

invalid:
	if (error)
		*error = "invalid alarm body";
	return false;
}
} // namespace

AlarmParseResult AlarmFrameParser::feed(const uint8_t *data, size_t size,
					std::vector<AlarmEvent> *events,
					std::string *error)
{
	if (error)
		error->clear();
	if (size > 0 && !data) {
		fail("null alarm frame data", error);
		return AlarmParseResult::Error;
	}
	if (buffer_.size() + size > kMaxPayloadSize + 8) {
		fail("alarm frame exceeds buffer limit", error);
		return AlarmParseResult::Error;
	}
	buffer_.insert(buffer_.end(), data, data + size);
	return drain(events, error);
}

AlarmParseResult AlarmFrameParser::drain(std::vector<AlarmEvent> *events,
					 std::string *error)
{
	bool processed = false;

	while (true) {
		if (buffer_.empty())
			return AlarmParseResult::Ok;
		if (buffer_.size() < 8)
			return processed ? AlarmParseResult::Ok :
					   AlarmParseResult::NeedMore;
		if (buffer_[0] != kTcpMarker) {
			fail("invalid TCP frame marker", error);
			return AlarmParseResult::Error;
		}
		uint32_t payload_size = read_be32(buffer_.data() + 4);
		if (payload_size < kRtpHeaderSize + kFrameHeaderSize ||
		    payload_size > kMaxPayloadSize) {
			fail("invalid alarm payload size", error);
			return AlarmParseResult::Error;
		}
		size_t frame_size = 8 + payload_size;
		if (buffer_.size() < frame_size)
			return processed ? AlarmParseResult::Ok :
					   AlarmParseResult::NeedMore;

		AlarmEvent event;
		if (!parse_event(buffer_.data() + 8, payload_size, &event, error)) {
			if (error && !error->empty()) {
				buffer_.clear();
				return AlarmParseResult::Error;
			}
			buffer_.clear();
			return AlarmParseResult::Error;
		}
		if (event.type >= 2 && event.type <= 4 && events)
			events->push_back(std::move(event));
		buffer_.erase(buffer_.begin(), buffer_.begin() + frame_size);
		processed = true;
	}
}

void AlarmFrameParser::fail(const std::string &message, std::string *error)
{
	buffer_.clear();
	if (error)
		*error = message;
}
