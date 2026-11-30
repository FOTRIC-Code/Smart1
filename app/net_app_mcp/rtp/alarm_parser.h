#ifndef NET_APP_MCP_ALARM_PARSER_H
#define NET_APP_MCP_ALARM_PARSER_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct AlarmEvent {
	uint32_t alarm_id = 0;
	uint32_t type = 0;
	uint64_t timestamp_us = 0;
	std::string serial_no;
	std::string device_name;
	std::string device_ip;
	uint16_t link_port = 0;
	std::string source_ip;
	uint16_t source_port = 0;
	uint32_t channel_id = 0;
	uint32_t motion_level = 0;
	float temperature = 0.0f;
	float threshold = 0.0f;
	float baseline = 0.0f;
	float slope = 0.0f;
	std::string message;
};

enum class AlarmParseResult {
	Ok,
	NeedMore,
	Error
};

class AlarmFrameParser {
public:
	AlarmParseResult feed(const uint8_t *data, size_t size,
			      std::vector<AlarmEvent> *events, std::string *error);

private:
	AlarmParseResult drain(std::vector<AlarmEvent> *events, std::string *error);
	void fail(const std::string &message, std::string *error);

	std::vector<uint8_t> buffer_;
};

#endif
