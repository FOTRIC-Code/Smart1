#include "net_app/health.h"

#include "net_app/backend.h"
#include "net_app/http_client.h"

extern "C" {
#include "time_util.h"
}

#include <chrono>

HealthMonitor::HealthMonitor(std::shared_ptr<HttpClient> client)
	: client_(std::move(client))
{
}

HealthMonitor::~HealthMonitor()
{
	stop();
}

void HealthMonitor::start()
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (running_)
		return;
	stopping_ = false;
	running_ = true;
	snapshot_.state = HealthState::Probing;
	thread_ = std::thread(&HealthMonitor::run, this);
}

void HealthMonitor::stop()
{
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (!running_)
			return;
		stopping_ = true;
	}
	if (thread_.joinable())
		thread_.join();
	std::lock_guard<std::mutex> lock(mutex_);
	running_ = false;
}

HealthSnapshot HealthMonitor::snapshot() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	HealthSnapshot copy;
	copy.state = snapshot_.state;
	copy.has_last_success = snapshot_.has_last_success;
	copy.last_success = snapshot_.last_success;
	copy.last_error = snapshot_.last_error;
	copy.device_info = json_clone(snapshot_.device_info.get());
	return copy;
}

bool HealthMonitor::wait_for(int milliseconds)
{
	int waited = 0;

	while (waited < milliseconds) {
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (stopping_)
				return true;
		}
		int step = milliseconds - waited < 20 ? milliseconds - waited : 20;
		std::this_thread::sleep_for(std::chrono::milliseconds(step));
		waited += step;
	}
	std::lock_guard<std::mutex> lock(mutex_);
	return stopping_;
}

void HealthMonitor::run()
{
	int delay_ms = 0;
	int failure_count = 0;

	while (true) {
		if (delay_ms > 0 && wait_for(delay_ms))
			break;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (stopping_)
				break;
			snapshot_.state = HealthState::Probing;
		}
		probe();
		HealthSnapshot current = snapshot();
		if (current.state == HealthState::Ready) {
			failure_count = 0;
			delay_ms = 2000;
		} else {
			if (failure_count < 5)
				++failure_count;
			delay_ms = 250 << (failure_count - 1);
			if (delay_ms > 5000)
				delay_ms = 5000;
		}
	}
}

void HealthMonitor::probe()
{
	BackendResult result = parse_backend_response(client_->get("system/device_info"));
	std::lock_guard<std::mutex> lock(mutex_);

	if (stopping_)
		return;
	if (result.ok && cJSON_IsObject(result.data.get())) {
		snapshot_.state = HealthState::Ready;
		snapshot_.has_last_success = true;
		snapshot_.last_success = static_cast<int64_t>(time_now_sec());
		snapshot_.last_error.clear();
		snapshot_.device_info = json_clone(result.data.get());
		return;
	}
	snapshot_.state = result.http_status == 0 && !result.ok ?
		HealthState::Down : HealthState::Degraded;
	snapshot_.last_error = result.message.empty() ? result.error_kind : result.message;
}

const char *health_state_name(HealthState state)
{
	switch (state) {
	case HealthState::Probing:
		return "PROBING";
	case HealthState::Ready:
		return "READY";
	case HealthState::Degraded:
		return "DEGRADED";
	default:
		return "DOWN";
	}
}

Json HealthMonitor::status_json() const
{
	HealthSnapshot current = snapshot();
	Json root(cJSON_CreateObject());

	cJSON_AddStringToObject(root.get(), "state", health_state_name(current.state));
	if (current.has_last_success)
		cJSON_AddNumberToObject(root.get(), "last_success",
			static_cast<double>(current.last_success));
	else
		cJSON_AddNullToObject(root.get(), "last_success");
	if (current.last_error.empty())
		cJSON_AddNullToObject(root.get(), "last_error");
	else
		cJSON_AddStringToObject(root.get(), "last_error", current.last_error.c_str());
	if (current.device_info)
		cJSON_AddItemToObject(root.get(), "device_info", current.device_info.release());
	else
		cJSON_AddNullToObject(root.get(), "device_info");
	cJSON_AddStringToObject(root.get(), "uvc_ready", "UNKNOWN");
	return root;
}
