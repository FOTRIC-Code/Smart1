#ifndef NET_APP_MCP_BACKEND_H
#define NET_APP_MCP_BACKEND_H

#include "mcp/json.h"
#include "net_app/http_client.h"

#include <string>

struct BackendResult {
	bool ok = false;
	std::string error_kind;
	int http_status = 0;
	long code = 0;
	std::string message;
	Json data;
};

BackendResult parse_backend_response(HttpResponse response);

#endif
