#ifndef NET_APP_MCP_ALARM_CLIENT_H
#define NET_APP_MCP_ALARM_CLIENT_H

#include "mcp/json.h"
#include "rtp/alarm_buffer.h"
#include "rtp/alarm_parser.h"

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

struct mg_connection;
struct mg_mgr;

struct AlarmStreamSnapshot {
	std::string state = "STOPPED";
	std::string last_error;
	uint64_t reconnects = 0;
	uint64_t received = 0;
	int64_t last_event_sec = 0;
};

class RtpAlarmClient {
public:
	RtpAlarmClient(std::string host, int port, AlarmEventBuffer &buffer);
	~RtpAlarmClient();

	void start(mg_mgr *manager);
	void stop();
	void tick();
	AlarmStreamSnapshot snapshot() const;
	void list_events(uint64_t after_cursor, size_t limit,
			 std::vector<CursorAlarmEvent> *events,
			 uint64_t *next_cursor) const;
	uint64_t dropped_events() const;
	uint64_t oldest_cursor() const;
	Json status_json() const;

private:
	static void event_handler(mg_connection *connection, int event, void *event_data);
	void handle_event(mg_connection *connection, int event, void *event_data);
	void connect_now();
	void schedule_retry(const std::string &error);
	void process_frame_bytes(const uint8_t *data, size_t size);
	void set_state(const std::string &state, const std::string &error = std::string());

	std::string host_;
	int port_;
	AlarmEventBuffer &buffer_;
	AlarmFrameParser parser_;
	mg_mgr *manager_ = nullptr;
	mg_connection *connection_ = nullptr;
	bool started_ = false;
	bool handshaken_ = false;
	bool has_connected_ = false;
	int retry_ms_ = 250;
	int64_t connect_started_ms_ = 0;
	int64_t next_retry_ms_ = 0;
	std::string handshake_;
	AlarmStreamSnapshot snapshot_;
	mutable std::mutex mutex_;
};

#endif
