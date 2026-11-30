#ifndef NET_APP_MCP_SERVICE_H
#define NET_APP_MCP_SERVICE_H

#include "tools/registry.h"

#include <string>
#include <utility>
#include <vector>

struct McpHttpRequest {
	std::string method;
	std::string uri;
	std::vector<std::pair<std::string, std::string>> headers;
	std::string body;
};

struct McpHttpResponse {
	int status = 200;
	std::string content_type = "application/json";
	std::vector<std::pair<std::string, std::string>> headers;
	std::string body;
};

class McpService {
public:
	McpService(std::string listen_host, int listen_port, std::string token,
		   std::vector<std::string> allowed_hosts, ToolRegistry &tools);
	McpHttpResponse handle(const McpHttpRequest &request);
	bool should_async(const McpHttpRequest &request) const;
	McpHttpResponse overloaded(const McpHttpRequest &request) const;

private:
	std::string listen_host_;
	int listen_port_;
	std::string token_;
	std::vector<std::string> allowed_hosts_;
	ToolRegistry &tools_;
};

#endif
