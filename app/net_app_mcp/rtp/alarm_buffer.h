#ifndef NET_APP_MCP_ALARM_BUFFER_H
#define NET_APP_MCP_ALARM_BUFFER_H

#include "rtp/alarm_parser.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

struct CursorAlarmEvent {
	uint64_t cursor = 0;
	AlarmEvent event;
};

class AlarmEventBuffer {
public:
	explicit AlarmEventBuffer(size_t capacity = 256);

	uint64_t append(AlarmEvent event);
	void list(uint64_t after_cursor, size_t limit,
		  std::vector<CursorAlarmEvent> *events, uint64_t *next_cursor) const;
	size_t size() const;
	uint64_t dropped() const;
	uint64_t oldest_cursor() const;

private:
	size_t capacity_;
	uint64_t next_cursor_ = 1;
	uint64_t dropped_ = 0;
	std::deque<CursorAlarmEvent> events_;
	mutable std::mutex mutex_;
};

#endif
