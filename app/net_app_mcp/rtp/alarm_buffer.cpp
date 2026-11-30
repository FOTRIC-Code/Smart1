#include "rtp/alarm_buffer.h"

#include <algorithm>

AlarmEventBuffer::AlarmEventBuffer(size_t capacity)
	: capacity_(capacity == 0 ? 1 : capacity)
{
}

uint64_t AlarmEventBuffer::append(AlarmEvent event)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (events_.size() >= capacity_) {
		events_.pop_front();
		++dropped_;
	}
	uint64_t cursor = next_cursor_++;
	events_.push_back(CursorAlarmEvent{cursor, std::move(event)});
	return cursor;
}

void AlarmEventBuffer::list(uint64_t after_cursor, size_t limit,
			    std::vector<CursorAlarmEvent> *events,
			    uint64_t *next_cursor) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	size_t copied = 0;

	if (events)
		events->clear();
	limit = std::max<size_t>(limit, 1);
	for (const CursorAlarmEvent &event : events_) {
		if (event.cursor <= after_cursor)
			continue;
		if (copied >= limit)
			break;
		if (events)
			events->push_back(event);
		after_cursor = event.cursor;
		++copied;
	}
	if (next_cursor)
		*next_cursor = after_cursor;
}

size_t AlarmEventBuffer::size() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return events_.size();
}

uint64_t AlarmEventBuffer::dropped() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return dropped_;
}

uint64_t AlarmEventBuffer::oldest_cursor() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return events_.empty() ? 0 : events_.front().cursor;
}
