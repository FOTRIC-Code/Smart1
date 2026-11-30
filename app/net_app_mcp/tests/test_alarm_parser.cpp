#include "rtp/alarm_buffer.h"
#include "rtp/alarm_parser.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

static void scenario(int number, bool condition)
{
	if (!condition)
		fprintf(stderr, "scenario %d failed\n", number);
	assert(condition);
}

static void put_le16(std::vector<uint8_t> *out, uint16_t value)
{
	out->push_back(static_cast<uint8_t>(value));
	out->push_back(static_cast<uint8_t>(value >> 8));
}

static void put_le32(std::vector<uint8_t> *out, uint32_t value)
{
	for (int i = 0; i < 4; ++i)
		out->push_back(static_cast<uint8_t>(value >> (8 * i)));
}

static void put_le64(std::vector<uint8_t> *out, uint64_t value)
{
	for (int i = 0; i < 8; ++i)
		out->push_back(static_cast<uint8_t>(value >> (8 * i)));
}

static void put_be16(std::vector<uint8_t> *out, uint16_t value)
{
	out->push_back(static_cast<uint8_t>(value >> 8));
	out->push_back(static_cast<uint8_t>(value));
}

static void put_be32(std::vector<uint8_t> *out, uint32_t value)
{
	for (int i = 3; i >= 0; --i)
		out->push_back(static_cast<uint8_t>(value >> (8 * i)));
}

static void put_float(std::vector<uint8_t> *out, float value)
{
	uint32_t bits;
	memcpy(&bits, &value, sizeof(bits));
	put_le32(out, bits);
}

static void put_text(std::vector<uint8_t> *out, const std::string &text, size_t size)
{
	size_t copied = text.size() < size ? text.size() : size;

	out->insert(out->end(), text.begin(), text.begin() + copied);
	out->insert(out->end(), size - copied, 0);
}

static std::vector<uint8_t> build_frame(uint32_t type, uint32_t alarm_id,
					const std::string &message,
					bool invalid_message_length = false)
{
	std::vector<uint8_t> body;
	std::vector<uint8_t> info;
	std::vector<uint8_t> payload;
	std::vector<uint8_t> frame;
	const uint16_t link_port = 80;
	const uint16_t source_port = 81;
	const uint32_t channel_id = 101;
	const uint64_t timestamp = 1710000000000000ULL;

	put_le32(&body, type);
	put_text(&body, "SN123", 64);
	put_text(&body, "Cube", 128);
	put_le16(&body, link_port);
	put_text(&body, "192.168.1.10", 128);

	put_le64(&info, timestamp);
	put_text(&info, "192.168.1.10", 64);
	put_le16(&info, source_port);
	put_le32(&info, channel_id);
	if (type == 2) {
		put_le32(&info, 17);
	} else if (type == 3) {
		put_float(&info, 85.25f);
		put_float(&info, 80.0f);
	} else if (type == 4) {
		put_float(&info, 37.75f);
		put_float(&info, 36.5f);
		put_float(&info, 0.0125f);
	} else {
		put_le32(&info, 0);
	}
	put_le32(&info, invalid_message_length ? 97 : static_cast<uint32_t>(message.size()));
	info.insert(info.end(), message.begin(), message.end());

	put_le32(&body, static_cast<uint32_t>(info.size()));
	body.insert(body.end(), info.begin(), info.end());
	put_le32(&body, alarm_id);

	payload.push_back(0x80);
	payload.push_back(96);
	put_be16(&payload, 7);
	put_be32(&payload, static_cast<uint32_t>(timestamp / 1000));
	put_le16(&payload, 2);
	put_le16(&payload, 0);
	put_le32(&payload, static_cast<uint32_t>(body.size()));
	put_le64(&payload, timestamp);
	payload.insert(payload.end(), body.begin(), body.end());

	frame.push_back(0x24);
	frame.insert(frame.end(), 3, 0);
	put_be32(&frame, static_cast<uint32_t>(payload.size()));
	frame.insert(frame.end(), payload.begin(), payload.end());
	return frame;
}

static void append(std::vector<uint8_t> *target, const std::vector<uint8_t> &source)
{
	target->insert(target->end(), source.begin(), source.end());
}

int main()
{
	{
		AlarmFrameParser parser;
		std::vector<AlarmEvent> events;
		std::string error;
		std::vector<uint8_t> wire;
		append(&wire, build_frame(2, 12, "intrusion"));
		append(&wire, build_frame(3, 13, "high temp"));
		append(&wire, build_frame(4, 14, "temp detect"));
		AlarmParseResult parsed = parser.feed(wire.data(), wire.size(), &events, &error);
		if (parsed != AlarmParseResult::Ok)
			fprintf(stderr, "parser result=%d error=%s bytes=%zu events=%zu\n",
				static_cast<int>(parsed), error.c_str(), wire.size(), events.size());
		scenario(1, parsed == AlarmParseResult::Ok);
		scenario(2, events.size() == 3);
		scenario(3, events[0].type == 2 && events[0].alarm_id == 12 &&
			events[0].motion_level == 17 && events[0].message == "intrusion");
		scenario(4, events[1].type == 3 && fabsf(events[1].temperature - 85.25f) < 0.001f &&
			fabsf(events[1].threshold - 80.0f) < 0.001f);
		scenario(5, events[2].type == 4 && fabsf(events[2].slope - 0.0125f) < 0.00001f);
		scenario(6, events[2].serial_no == "SN123" && events[2].device_name == "Cube" &&
			events[2].source_ip == "192.168.1.10" && events[2].channel_id == 101);
		scenario(7, events[2].link_port == 80 && events[2].source_port == 81);
	}
	{
		AlarmFrameParser parser;
		std::vector<AlarmEvent> events;
		std::string error;
		std::vector<uint8_t> frame = build_frame(2, 20, "split");
		size_t first = frame.size() / 3;
		scenario(10, parser.feed(frame.data(), first, &events, &error) ==
			AlarmParseResult::NeedMore);
		scenario(11, parser.feed(frame.data() + first, frame.size() - first,
			&events, &error) == AlarmParseResult::Ok);
		scenario(12, events.size() == 1 && events[0].alarm_id == 20);
	}
	{
		AlarmFrameParser parser;
		std::vector<AlarmEvent> events;
		std::string error;
		std::vector<uint8_t> frame = build_frame(2, 30, "short");
		scenario(20, parser.feed(frame.data(), frame.size() - 1, &events, &error) ==
			AlarmParseResult::NeedMore);
	}
	{
		AlarmFrameParser parser;
		std::vector<AlarmEvent> events;
		std::string error;
		std::vector<uint8_t> frame = build_frame(2, 40, "marker");
		frame[0] = 0;
		scenario(30, parser.feed(frame.data(), frame.size(), &events, &error) ==
			AlarmParseResult::Error && !error.empty());
	}
	{
		AlarmFrameParser parser;
		std::vector<AlarmEvent> events;
		std::string error;
		std::vector<uint8_t> frame = build_frame(99, 50, "unknown");
		scenario(40, parser.feed(frame.data(), frame.size(), &events, &error) ==
			AlarmParseResult::Ok && events.empty());
	}
	{
		AlarmFrameParser parser;
		std::vector<AlarmEvent> events;
		std::string error;
		std::vector<uint8_t> frame = build_frame(2, 60, "bad", true);
		scenario(50, parser.feed(frame.data(), frame.size(), &events, &error) ==
			AlarmParseResult::Error && !error.empty());
	}
	{
		AlarmEventBuffer buffer(2);
		AlarmEvent first;
		AlarmEvent second;
		AlarmEvent third;
		first.alarm_id = 1;
		second.alarm_id = 2;
		third.alarm_id = 3;
		scenario(60, buffer.append(first) == 1);
		scenario(61, buffer.append(second) == 2);
		scenario(62, buffer.append(third) == 3);
		scenario(63, buffer.size() == 2 && buffer.dropped() == 1 &&
			buffer.oldest_cursor() == 2);
		std::vector<CursorAlarmEvent> listed;
		uint64_t next = 0;
		buffer.list(0, 10, &listed, &next);
		scenario(64, listed.size() == 2 && listed[0].event.alarm_id == 2 &&
			listed[1].event.alarm_id == 3 && next == 3);
		buffer.list(2, 1, &listed, &next);
		scenario(65, listed.size() == 1 && listed[0].event.alarm_id == 3 && next == 3);
	}
	printf("alarm parser scenarios passed\n");
	return 0;
}
