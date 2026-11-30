#include "mcp/service.h"

#include "mcp/security.h"

#include <algorithm>
#include <cctype>
#include <cstring>

static const char *MODERN_VERSION = "2026-07-28";
static const char *LEGACY_VERSION = "2025-11-25";
static const char *META_VERSION = "io.modelcontextprotocol/protocolVersion";
static const char *META_SERVER_INFO = "io.modelcontextprotocol/serverInfo";
static const char *META_CLIENT_CAPABILITIES = "io.modelcontextprotocol/clientCapabilities";

static std::string header(const McpHttpRequest &request, const char *name)
{
	for (const auto &item : request.headers) {
		if (item.first.size() == std::strlen(name) &&
		    std::equal(item.first.begin(), item.first.end(), name, [](char a, char b) {
			return std::tolower(static_cast<unsigned char>(a)) ==
			       std::tolower(static_cast<unsigned char>(b));
		    }))
			return item.second;
	}
	return std::string();
}

static McpHttpResponse response(int status, Json body)
{
	McpHttpResponse result;

	result.status = status;
	if (body)
		result.body = json_print(body.get());
	return result;
}

static McpHttpResponse empty_response(int status)
{
	McpHttpResponse result;
	result.status = status;
	result.content_type.clear();
	return result;
}

static Json supported_versions()
{
	Json versions(cJSON_CreateArray());
	cJSON_AddItemToArray(versions.get(), cJSON_CreateString(MODERN_VERSION));
	cJSON_AddItemToArray(versions.get(), cJSON_CreateString(LEGACY_VERSION));
	return versions;
}

static McpHttpResponse rpc_error_with_data(int http_status, const cJSON *id, int code,
					   const std::string &message, Json data)
{
	Json root(cJSON_CreateObject());
	Json error(cJSON_CreateObject());

	cJSON_AddStringToObject(root.get(), "jsonrpc", "2.0");
	if (id)
		cJSON_AddItemToObject(root.get(), "id", json_clone(id).release());
	else
		cJSON_AddNullToObject(root.get(), "id");
	cJSON_AddNumberToObject(error.get(), "code", code);
	cJSON_AddStringToObject(error.get(), "message", message.c_str());
	if (data)
		cJSON_AddItemToObject(error.get(), "data", data.release());
	cJSON_AddItemToObject(root.get(), "error", error.release());
	return response(http_status, std::move(root));
}

static McpHttpResponse rpc_error(int http_status, const cJSON *id, int code,
				 const std::string &message)
{
	return rpc_error_with_data(http_status, id, code, message, Json());
}

static McpHttpResponse unsupported_version(const cJSON *id, const std::string &message)
{
	Json data(cJSON_CreateObject());
	cJSON_AddItemToObject(data.get(), "supported", supported_versions().release());
	return rpc_error_with_data(400, id, -32022, message, std::move(data));
}

static McpHttpResponse rpc_result(const cJSON *id, Json result)
{
	Json root(cJSON_CreateObject());

	cJSON_AddStringToObject(root.get(), "jsonrpc", "2.0");
	if (id)
		cJSON_AddItemToObject(root.get(), "id", json_clone(id).release());
	else
		cJSON_AddNullToObject(root.get(), "id");
	cJSON_AddItemToObject(root.get(), "result", result.release());
	return response(200, std::move(root));
}

static Json server_info()
{
	Json info(cJSON_CreateObject());
	cJSON_AddStringToObject(info.get(), "name", "net_app_mcp");
	cJSON_AddStringToObject(info.get(), "title", "Parkia.Cube net_app MCP");
	cJSON_AddStringToObject(info.get(), "version", "0.1.0");
	return info;
}

static void add_modern_metadata(cJSON *result, bool cacheable)
{
	Json meta(cJSON_CreateObject());
	cJSON_AddStringToObject(result, "resultType", "complete");
	if (cacheable) {
		cJSON_AddNumberToObject(result, "ttlMs", 5000);
		cJSON_AddStringToObject(result, "cacheScope", "private");
	}
	cJSON_AddItemToObject(meta.get(), META_SERVER_INFO, server_info().release());
	cJSON_AddItemToObject(result, "_meta", meta.release());
}

static Json capabilities()
{
	Json capabilities(cJSON_CreateObject());
	Json tools(cJSON_CreateObject());
	Json resources(cJSON_CreateObject());
	cJSON_AddBoolToObject(tools.get(), "listChanged", false);
	cJSON_AddBoolToObject(resources.get(), "subscribe", false);
	cJSON_AddBoolToObject(resources.get(), "listChanged", false);
	cJSON_AddItemToObject(capabilities.get(), "tools", tools.release());
	cJSON_AddItemToObject(capabilities.get(), "resources", resources.release());
	return capabilities;
}

static Json resource_descriptor()
{
	Json resource(cJSON_CreateObject());
	cJSON_AddStringToObject(resource.get(), "uri", "net_app://status");
	cJSON_AddStringToObject(resource.get(), "name", "net_app status");
	cJSON_AddStringToObject(resource.get(), "description",
		"Connectivity, last probe and cached device_info; not UVC readiness.");
	cJSON_AddStringToObject(resource.get(), "mimeType", "application/json");
	return resource;
}

static bool valid_id(const cJSON *id)
{
	return id && (cJSON_IsString(id) || cJSON_IsNumber(id));
}

static bool only_members(const cJSON *object, const std::vector<std::string> &allowed)
{
	if (!cJSON_IsObject(object))
		return false;
	for (const cJSON *item = object->child; item; item = item->next) {
		if (!item->string || std::find(allowed.begin(), allowed.end(), item->string) == allowed.end())
			return false;
	}
	return true;
}

McpService::McpService(std::string listen_host, int listen_port, std::string token,
		       std::vector<std::string> allowed_hosts, ToolRegistry &tools)
	: listen_host_(std::move(listen_host)), listen_port_(listen_port),
	  token_(std::move(token)), allowed_hosts_(std::move(allowed_hosts)), tools_(tools)
{
}

bool McpService::should_async(const McpHttpRequest &request) const
{
	Json root = json_parse(request.body);
	const cJSON *method = json_member(root.get(), "method");
	const cJSON *params = json_member(root.get(), "params");
	const cJSON *name = json_member(params, "name");

	return cJSON_IsString(method) &&
	       std::strcmp(method->valuestring, "tools/call") == 0 &&
	       (!cJSON_IsString(name) ||
		(std::strcmp(name->valuestring, "net_app_status") != 0 &&
		 std::strcmp(name->valuestring, "net_app_alarm_events") != 0));
}

McpHttpResponse McpService::overloaded(const McpHttpRequest &request) const
{
	Json root = json_parse(request.body);
	const cJSON *id = json_member(root.get(), "id");

	return rpc_error(503, id, -32603, "MCP worker queue is full");
}

McpHttpResponse McpService::handle(const McpHttpRequest &request)
{
	if (request.uri != "/mcp")
		return empty_response(404);
	if (request.method == "GET" || request.method == "DELETE")
		return empty_response(405);
	if (request.method != "POST")
		return empty_response(405);
	if (!host_header_allowed(header(request, "Host"), listen_host_, listen_port_, allowed_hosts_))
		return empty_response(403);
	std::string origin = header(request, "Origin");
	if (!origin.empty() && !origin_allowed(origin, listen_host_, listen_port_, allowed_hosts_))
		return empty_response(403);
	if (!token_.empty() && !bearer_token_valid(header(request, "Authorization"), token_)) {
		McpHttpResponse denied = rpc_error(401, nullptr, -32001, "Unauthorized");
		denied.headers.emplace_back("WWW-Authenticate", "Bearer realm=\"net_app_mcp\"");
		return denied;
	}
	if (request.body.size() > 1024 * 1024)
		return rpc_error(413, nullptr, -32600, "Request body too large");

	Json root = json_parse(request.body);
	if (!root)
		return rpc_error(400, nullptr, -32700, "Parse error");
	const cJSON *jsonrpc = json_member(root.get(), "jsonrpc");
	const cJSON *method_value = json_member(root.get(), "method");
	const cJSON *id = json_member(root.get(), "id");
	const cJSON *params = json_member(root.get(), "params");
	if (!cJSON_IsObject(root.get()) || !cJSON_IsString(jsonrpc) ||
	    std::strcmp(jsonrpc->valuestring, "2.0") != 0 || !cJSON_IsString(method_value) ||
	    (id && !valid_id(id)) || (params && !cJSON_IsObject(params)))
		return rpc_error(400, id, -32600, "Invalid Request");
	std::string method = method_value->valuestring;
	if (method != "notifications/initialized" && !id)
		return rpc_error(400, nullptr, -32600, "Request id is required");
	std::string version = header(request, "MCP-Protocol-Version");
	bool modern = version == MODERN_VERSION;
	if (!version.empty() && version != MODERN_VERSION && version != LEGACY_VERSION)
		return unsupported_version(id, "Unsupported MCP protocol version");
	if (version == MODERN_VERSION || (version.empty() && method == "server/discover"))
		modern = true;
	else
		modern = false;
	if (modern && version != MODERN_VERSION)
		return unsupported_version(id, "MCP-Protocol-Version is required");
	if (modern && header(request, "Mcp-Method") != method)
		return rpc_error(400, id, -32020, "Mcp-Method does not match body method");
	if (!modern && !header(request, "Mcp-Method").empty() &&
	    header(request, "Mcp-Method") != method)
		return rpc_error(200, id, -32020, "Mcp-Method does not match body method");
	if (modern) {
		const cJSON *meta = json_member(params, "_meta");
		const cJSON *meta_version = json_member(meta, META_VERSION);
		const cJSON *client_capabilities = json_member(meta, META_CLIENT_CAPABILITIES);
		if (!cJSON_IsString(meta_version) ||
		    std::strcmp(meta_version->valuestring, MODERN_VERSION) != 0 ||
		    !cJSON_IsObject(client_capabilities))
			return rpc_error(200, id, -32602, "Missing or invalid modern params._meta");
	}

	if (modern && method == "server/discover") {
		Json result(cJSON_CreateObject());
		cJSON_AddItemToObject(result.get(), "supportedVersions", supported_versions().release());
		cJSON_AddItemToObject(result.get(), "capabilities", capabilities().release());
		add_modern_metadata(result.get(), true);
		return rpc_result(id, std::move(result));
	}
	if (!modern && method == "initialize") {
		const cJSON *requested = json_member(params, "protocolVersion");
		const cJSON *client_capabilities = json_member(params, "capabilities");
		if (!cJSON_IsString(requested) || !cJSON_IsObject(client_capabilities))
			return rpc_error(200, id, -32602, "initialize requires protocolVersion and capabilities");
		Json result(cJSON_CreateObject());
		cJSON_AddStringToObject(result.get(), "protocolVersion", LEGACY_VERSION);
		cJSON_AddItemToObject(result.get(), "capabilities", capabilities().release());
		cJSON_AddItemToObject(result.get(), "serverInfo", server_info().release());
		return rpc_result(id, std::move(result));
	}
	if (!modern && method == "notifications/initialized")
		return empty_response(202);
	if (!modern && method == "ping")
		return rpc_result(id, Json(cJSON_CreateObject()));

	if (method == "tools/list") {
		Json result(cJSON_CreateObject());
		cJSON_AddItemToObject(result.get(), "tools", tools_.list().release());
		if (modern)
			add_modern_metadata(result.get(), true);
		return rpc_result(id, std::move(result));
	}
	if (method == "tools/call") {
		const cJSON *name = json_member(params, "name");
		const cJSON *arguments = json_member(params, "arguments");
		if (!cJSON_IsString(name) || (arguments && !cJSON_IsObject(arguments)) ||
		    !only_members(params, {"name", "arguments", "_meta"}))
			return rpc_error(200, id, -32602, "Invalid tools/call params");
		if (modern && header(request, "Mcp-Name") != name->valuestring)
			return rpc_error(400, id, -32020, "Mcp-Name does not match tool name");
		Json empty(cJSON_CreateObject());
		if (!arguments)
			arguments = empty.get();
		ToolResult called = tools_.call(name->valuestring, arguments);
		Json result(cJSON_CreateObject());
		Json content(cJSON_CreateArray());
		Json text(cJSON_CreateObject());
		cJSON_AddStringToObject(text.get(), "type", "text");
		std::string printed = json_print(called.structured.get());
		cJSON_AddStringToObject(text.get(), "text", printed.c_str());
		cJSON_AddItemToArray(content.get(), text.release());
		cJSON_AddItemToObject(result.get(), "content", content.release());
		cJSON_AddItemToObject(result.get(), "structuredContent", called.structured.release());
		cJSON_AddBoolToObject(result.get(), "isError", called.is_error);
		if (modern)
			add_modern_metadata(result.get(), false);
		return rpc_result(id, std::move(result));
	}
	if (method == "resources/list") {
		Json result(cJSON_CreateObject());
		Json resources(cJSON_CreateArray());
		cJSON_AddItemToArray(resources.get(), resource_descriptor().release());
		cJSON_AddItemToObject(result.get(), "resources", resources.release());
		if (modern)
			add_modern_metadata(result.get(), true);
		return rpc_result(id, std::move(result));
	}
	if (method == "resources/read") {
		const cJSON *uri = json_member(params, "uri");
		if (!cJSON_IsString(uri) || !only_members(params, {"uri", "_meta"}))
			return rpc_error(200, id, -32602, "Invalid resources/read params");
		if (modern && header(request, "Mcp-Name") != uri->valuestring)
			return rpc_error(400, id, -32020, "Mcp-Name does not match resource URI");
		if (std::strcmp(uri->valuestring, "net_app://status") != 0)
			return rpc_error(200, id, modern ? -32602 : -32002, "Resource not found");
		Json status = tools_.call("net_app_status", Json(cJSON_CreateObject()).get()).structured;
		Json result(cJSON_CreateObject());
		Json contents(cJSON_CreateArray());
		Json item(cJSON_CreateObject());
		cJSON_AddStringToObject(item.get(), "uri", "net_app://status");
		cJSON_AddStringToObject(item.get(), "mimeType", "application/json");
		std::string printed = json_print(status.get());
		cJSON_AddStringToObject(item.get(), "text", printed.c_str());
		cJSON_AddItemToArray(contents.get(), item.release());
		cJSON_AddItemToObject(result.get(), "contents", contents.release());
		if (modern)
			add_modern_metadata(result.get(), true);
		return rpc_result(id, std::move(result));
	}
	return rpc_error(404, id, -32601, "Method not found");
}
