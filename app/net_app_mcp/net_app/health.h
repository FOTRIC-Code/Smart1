#ifndef NET_APP_MCP_HEALTH_H
#define NET_APP_MCP_HEALTH_H

#include "mcp/json.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

class HttpClient;

enum class HealthState {
	Down,
	Probing,
	Ready,
	Degraded
};

struct HealthSnapshot {
	HealthState state = HealthState::Down;
	bool has_last_success = false;
	int64_t last_success = 0;
	std::string last_error;
	Json device_info;
};

class HealthMonitor {
public:
	explicit HealthMonitor(std::shared_ptr<HttpClient> client);
	~HealthMonitor();
	void start();
	void stop();
	HealthSnapshot snapshot() const;
	Json status_json() const;

private:
	void run();
	void probe();
	bool wait_for(int milliseconds);

	std::shared_ptr<HttpClient> client_;
	mutable std::mutex mutex_;
	bool stopping_ = false;
	bool running_ = false;
	HealthSnapshot snapshot_;
	std::thread thread_;
};

const char *health_state_name(HealthState state);

#endif
