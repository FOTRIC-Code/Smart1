#ifndef NET_APP_MCP_TOOL_REGISTRY_H
#define NET_APP_MCP_TOOL_REGISTRY_H

#include "mcp/json.h"
#include "net_app/health.h"

#include <memory>
#include <string>
#include <vector>

class HttpClient;
class RtpAlarmClient;

struct ToolResult {
	Json structured;
	bool is_error = false;
};

class ToolRegistry {
public:
	ToolRegistry(std::shared_ptr<HttpClient> client, HealthMonitor &health,
		     RtpAlarmClient &alarm);
	Json list() const;
	ToolResult call(const std::string &name, const cJSON *arguments);

public:
	enum class PathArgument {
		None,
		StreamId,
		ChannelId,
		NetworkId,
		AlarmType,
		StorageId
	};
	enum class ValueArgument {
		None,
		Object,
		Array
	};
	enum class Special {
		None,
		Status,
		AlarmEvents,
		AlarmSearch,
		Upgrade
	};
	struct Definition {
		const char *name;
		const char *description;
		const char *method;
		const char *path;
		PathArgument path_argument;
		ValueArgument value_argument;
		Special special;
		bool idempotent;
		bool admin;
	};

private:
	static const std::vector<Definition> &definitions();
	static ToolResult error(const std::string &kind, const std::string &message);
	ToolResult alarm_events(const cJSON *arguments);
	ToolResult upgrade_device(const cJSON *arguments);
	ToolResult call_backend(const Definition &definition, const cJSON *arguments);

	std::shared_ptr<HttpClient> client_;
	HealthMonitor &health_;
	RtpAlarmClient &alarm_;
};

#endif
