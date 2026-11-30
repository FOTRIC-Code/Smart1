#include "rtp/alarm_client.h"

#include "log.h"
#include "mongoose.h"
#include "rtp/alarm_buffer.h"

extern "C" {
#include "time_util.h"
}

#include <chrono>
#include <cstring>
#include <vector>

static const size_t kMaxHandshakeSize = 8192;
static const int64_t kHandshakeTimeoutMs = 3000;

static int64_t steady_ms()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
}

RtpAlarmClient::RtpAlarmClient(std::string host, int port, AlarmEventBuffer &buffer)
	: host_(std::move(host)), port_(port), buffer_(buffer)
{
}

RtpAlarmClient::~RtpAlarmClient()
{
	stop();
}

void RtpAlarmClient::start(mg_mgr *manager)
{
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (started_)
			return;
		started_ = true;
		manager_ = manager;
		next_retry_ms_ = 0;
		snapshot_.state = "DISCONNECTED";
		snapshot_.last_error.clear();
		snapshot_.reconnects = 0;
		snapshot_.received = 0;
		snapshot_.last_event_sec = 0;
	}
	tick();
}

void RtpAlarmClient::stop()
{
	mg_connection *connection = nullptr;

	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (!started_)
			return;
		started_ = false;
		snapshot_.state = "STOPPED";
		connection = connection_;
		connection_ = nullptr;
	}
	if (connection)
		connection->is_closing = 1;
}

void RtpAlarmClient::tick()
{
	mg_connection *connection;

	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (!started_ || !manager_)
			return;
		connection = connection_;
		if (connection && !handshaken_ &&
		    connect_started_ms_ > 0 &&
		    steady_ms() - connect_started_ms_ > kHandshakeTimeoutMs) {
			connection->is_closing = 1;
			connection = nullptr;
			connection_ = nullptr;
			schedule_retry("alarm handshake timeout");
		}
		if (!connection && steady_ms() >= next_retry_ms_)
			connect_now();
	}
}

void RtpAlarmClient::connect_now()
{
	std::string url;
	bool reconnect;

	if (!manager_ || !started_)
		return;
	reconnect = has_connected_;
	if (host_.find(':') != std::string::npos)
		url = "tcp://[" + host_ + "]:" + std::to_string(port_);
	else
		url = "tcp://" + host_ + ":" + std::to_string(port_);
	handshaken_ = false;
	handshake_.clear();
	parser_ = AlarmFrameParser();
	connect_started_ms_ = steady_ms();
	connection_ = mg_connect(manager_, url.c_str(), event_handler, this);
	if (!connection_) {
		schedule_retry("alarm connect failed");
		return;
	}
	has_connected_ = true;
	if (reconnect)
		++snapshot_.reconnects;
	snapshot_.state = "CONNECTING";
	snapshot_.last_error.clear();
}

void RtpAlarmClient::schedule_retry(const std::string &error)
{
	connection_ = nullptr;
	handshaken_ = false;
	if (!started_)
		return;
	next_retry_ms_ = steady_ms() + retry_ms_;
	retry_ms_ = retry_ms_ >= 2500 ? 5000 : retry_ms_ * 2;
	snapshot_.state = "DISCONNECTED";
	snapshot_.last_error = error;
}

void RtpAlarmClient::set_state(const std::string &state, const std::string &error)
{
	std::lock_guard<std::mutex> lock(mutex_);
	snapshot_.state = state;
	snapshot_.last_error = error;
}

void RtpAlarmClient::process_frame_bytes(const uint8_t *data, size_t size)
{
	std::vector<AlarmEvent> events;
	std::string error;
	AlarmParseResult result = parser_.feed(data, size, &events, &error);

	if (result == AlarmParseResult::Error) {
		LOGW("alarm frame rejected: %s", error.c_str());
		std::lock_guard<std::mutex> lock(mutex_);
		snapshot_.last_error = error.empty() ? "alarm frame parse error" : error;
		if (connection_)
			connection_->is_closing = 1;
		return;
	}
	if (events.empty())
		return;
	std::lock_guard<std::mutex> lock(mutex_);
	for (AlarmEvent &event : events) {
		buffer_.append(std::move(event));
		++snapshot_.received;
	}
	snapshot_.last_event_sec = static_cast<int64_t>(time_now_sec());
}

void RtpAlarmClient::event_handler(mg_connection *connection, int event, void *event_data)
{
	RtpAlarmClient *client = static_cast<RtpAlarmClient *>(connection->fn_data);

	if (client)
		client->handle_event(connection, event, event_data);
}

void RtpAlarmClient::handle_event(mg_connection *connection, int event, void *event_data)
{
	if (event == MG_EV_CONNECT) {
		static const char handshake[] = "GET /session?role=alarm\r\n\r\n";
		mg_send(connection, handshake, sizeof(handshake) - 1);
		set_state("HANDSHAKING");
		return;
	}
	if (event == MG_EV_READ) {
		std::string input(
			reinterpret_cast<const char *>(connection->recv.buf),
			connection->recv.len);
		connection->recv.len = 0;
		if (!handshaken_) {
			std::string remainder;
			{
				std::unique_lock<std::mutex> lock(mutex_);
				if (!started_)
					return;
				handshake_.append(input);
				if (handshake_.size() > kMaxHandshakeSize) {
					connection->is_closing = 1;
					schedule_retry("alarm handshake too large");
					return;
				}
				size_t end = handshake_.find("\r\n\r\n");
				if (end == std::string::npos)
					return;
				if (handshake_.compare(0, 12, "HTTP/1.1 200") != 0 &&
				    handshake_.compare(0, 12, "HTTP/1.0 200") != 0) {
					connection->is_closing = 1;
					schedule_retry("alarm listener rejected handshake");
					return;
				}
				handshaken_ = true;
				connect_started_ms_ = 0;
				retry_ms_ = 250;
				snapshot_.state = "LISTENING";
				snapshot_.last_error.clear();
				remainder = handshake_.substr(end + 4);
				handshake_.clear();
			}
			if (!remainder.empty()) {
				process_frame_bytes(
					reinterpret_cast<const uint8_t *>(remainder.data()),
					remainder.size());
			}
			return;
		}
		process_frame_bytes(
			reinterpret_cast<const uint8_t *>(input.data()), input.size());
		return;
	}
	if (event == MG_EV_CLOSE) {
		std::lock_guard<std::mutex> lock(mutex_);
		if (connection != connection_)
			return;
		std::string error = snapshot_.last_error.empty() ?
			"alarm connection closed" : snapshot_.last_error;
		schedule_retry(error);
	}
}

AlarmStreamSnapshot RtpAlarmClient::snapshot() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return snapshot_;
}

void RtpAlarmClient::list_events(uint64_t after_cursor, size_t limit,
				 std::vector<CursorAlarmEvent> *events,
				 uint64_t *next_cursor) const
{
	buffer_.list(after_cursor, limit, events, next_cursor);
}

uint64_t RtpAlarmClient::dropped_events() const
{
	return buffer_.dropped();
}

uint64_t RtpAlarmClient::oldest_cursor() const
{
	return buffer_.oldest_cursor();
}

Json RtpAlarmClient::status_json() const
{
	AlarmStreamSnapshot current = snapshot();
	Json root(cJSON_CreateObject());

	cJSON_AddStringToObject(root.get(), "state", current.state.c_str());
	if (current.last_error.empty())
		cJSON_AddNullToObject(root.get(), "last_error");
	else
		cJSON_AddStringToObject(root.get(), "last_error",
			current.last_error.c_str());
	cJSON_AddNumberToObject(root.get(), "reconnects",
		static_cast<double>(current.reconnects));
	cJSON_AddNumberToObject(root.get(), "received",
		static_cast<double>(current.received));
	if (current.last_event_sec > 0)
		cJSON_AddNumberToObject(root.get(), "last_event_time",
			static_cast<double>(current.last_event_sec));
	else
		cJSON_AddNullToObject(root.get(), "last_event_time");
	return root;
}
